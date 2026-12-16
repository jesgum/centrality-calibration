import os
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor, as_completed

# --- Download settings ---
MAX_WORKERS = 16  # Number of jobs
TIMEOUT = 600     # Timeout in seconds

# --- Which files to download ---
DOWNLOAD_ANALYSIS_RESULTS = True   # AnalysisResults.root
DOWNLOAD_AO2D             = False   # AO2D.root

# Paths below are relative to the repository root
REPO_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIRECTORIES_FILE = "download/directories.txt"
# Generated from the analysis.xml of each directory; read by the later steps
RUN_NUMBERS_FILE = "download/runNumbers.txt"
# Full paths of the downloaded AO2Ds, one per line (usable as --aod-file @download/AO2Ds.txt)
AO2DS_FILE = "download/AO2Ds.txt"
DUMMY_DIR = "RAW_COPY_FROM_HY_SUBMITTED_JOBS_OUTPUT_DIRECTORY"
COLLECTION_FILE = "analysis.xml"
RUN_IN_LFN = re.compile(r"/(\d{6,})/")
# Input produced by another Hyperloop job (chained trains): follow it to that job's analysis.xml
HY_JOB_IN_LFN = re.compile(r"^(.*/hy_\d+)/")
# Origin of the input files, recognised from the start of the LFN
DATA_PREFIX = "/alice/data/"
MC_PREFIX = "/alice/sim/"
MC_FOLDER_SUFFIX = "_mc"  # MC is downloaded into e.g. ARs_mc/ instead of ARs/
TRY_MANUAL_MERGE_ON_FAILURE = True

# Derived list of (filename, tag, output_folder) triples for the enabled targets.
#   filename      — name on AliEn
#   tag           — prefix for local files, e.g. AR_<run>.root / AO2D_<run>.root
#   output_folder — local directory to download into (MC_FOLDER_SUFFIX is added for MC)
_TARGETS: list[tuple[str, str, str]] = []
if DOWNLOAD_ANALYSIS_RESULTS:
    _TARGETS.append(("AnalysisResults.root", "AR",   "ARs"))
if DOWNLOAD_AO2D:
    _TARGETS.append(("AO2D.root",            "AO2D", "AO2Ds"))


def parse_file(filepath):
    with open(filepath, "r") as f:
        content = f.read()
    return [x.strip() for x in content.split(",") if x.strip()]


def alien_ls(alien_path):
    """List contents of an AliEn directory. Returns list of entries or raises on failure."""
    result = subprocess.run(["alien_ls", alien_path], capture_output=True, text=True, timeout=60)
    if result.returncode != 0:
        raise RuntimeError(f"alien_ls failed on {alien_path}: {result.stderr.strip()}")
    return [e.strip() for e in result.stdout.splitlines() if e.strip()]


def read_collection_lfns(job_path):
    """Return the input LFNs listed in the job's analysis.xml."""
    with tempfile.TemporaryDirectory() as tmp_dir:
        local_xml = os.path.join(tmp_dir, COLLECTION_FILE)
        ok, err = download_single(f"{job_path}/{COLLECTION_FILE}", local_xml)
        if not ok:
            raise RuntimeError(f"could not download {job_path}/{COLLECTION_FILE}: {err}")
        return [entry.get("lfn", "") for entry in ET.parse(local_xml).iter("file")]


def get_run_number(run_path):
    """
    Read the run number from the input files listed in the job's analysis.xml.
    If the inputs are outputs of another Hyperloop job (chained trains),
    follow the chain through that job's analysis.xml until run numbers appear.
    Returns (run, kind) with kind "data" or "mc", taken from the LFN prefix.
    """
    runs, kinds = set(), set()
    to_visit, visited = [run_path], set()
    while to_visit:
        job_path = to_visit.pop()
        if job_path in visited:
            continue
        visited.add(job_path)
        for lfn in read_collection_lfns(job_path):
            parent = HY_JOB_IN_LFN.match(lfn)
            if parent:
                to_visit.append(parent.group(1))
                continue
            match = RUN_IN_LFN.search(lfn)
            if match:
                runs.add(match.group(1))
                if lfn.startswith(DATA_PREFIX):
                    kinds.add("data")
                elif lfn.startswith(MC_PREFIX):
                    kinds.add("mc")
                else:
                    raise RuntimeError(f"input is neither data ({DATA_PREFIX}) "
                                       f"nor MC ({MC_PREFIX}): {lfn}")
    chain = f" (followed {len(visited) - 1} parent job(s))" if len(visited) > 1 else ""
    if len(runs) != 1:
        raise RuntimeError(f"expected one run in {COLLECTION_FILE}{chain}, "
                           f"found {sorted(runs) or 'none'}")
    if len(kinds) != 1:
        raise RuntimeError(f"inputs mix data and MC{chain}")
    return runs.pop(), kinds.pop()


def download_single(alien_path, local_path):
    """Download one file from AliEn. Returns (success, error_message)."""
    result = subprocess.run(
        ["alien_cp", "-q", alien_path, f"file:{local_path}"],
        capture_output=True, text=True, timeout=TIMEOUT,
    )
    if result.returncode == 0:
        return True, None
    return False, result.stderr.strip()


def download_file(run_path, run_num, filename, tag, folder):
    """
    Primary download attempt: grab `filename` directly from the run path.
    Returns (success, error).
    """
    alien_path = f"{run_path}/{filename}"
    local_file  = f"{folder}/{tag}_{run_num}.root"
    try:
        result = subprocess.run(
            ["alien_cp", "-q", alien_path, f"file:{local_file}"],
            capture_output=True, text=True, timeout=TIMEOUT,
        )
        if result.returncode == 0:
            return True, None
        return False, result.stderr.strip()
    except subprocess.TimeoutExpired:
        return False, "Timeout after {TIMEOUT}s"
    except Exception as e:
        return False, str(e)


def download_subjob(run_path, subdir, run_num, filename, tag, tmp_dir):
    """
    Download one sub-job file into tmp_dir.
    Returns (local_path, error) — local_path is None on failure.
    """
    alien_file = f"{run_path}/{subdir}/{filename}"
    safe_name  = subdir.replace("/", "_").strip("_") or "job"
    local_file = os.path.join(tmp_dir, f"{tag}_{run_num}_{safe_name}.root")
    try:
        ok, err = download_single(alien_file, local_file)
        return (local_file, None) if ok else (None, f"{subdir}: {err}")
    except subprocess.TimeoutExpired:
        return None, f"{subdir}: timeout"
    except Exception as e:
        return None, f"{subdir}: {e}"


def run_hadd(output_file, input_files, run_num, tag, folder):
    """
    Merge input_files into output_file with hadd, then clean up the tmp dir.
    Returns (run_num, tag, folder, success, error).
    """
    tmp_dir = os.path.dirname(input_files[0])
    try:
        try:
            result = subprocess.run(
                ["hadd", "-f", output_file] + input_files,
                capture_output=True, text=True, timeout=600,
            )
            if result.returncode != 0:
                return run_num, tag, folder, False, f"hadd failed: {result.stderr.strip()}"
        except subprocess.TimeoutExpired:
            return run_num, tag, folder, False, "hadd timed out after 600s"
        except FileNotFoundError:
            return run_num, tag, folder, False, "hadd not found — is ROOT available in PATH?"
        return run_num, tag, folder, True, None
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    os.chdir(REPO_DIR)
    if not _TARGETS:
        print("Error: both DOWNLOAD_ANALYSIS_RESULTS and DOWNLOAD_AO2D are False. "
              "Nothing to do.")
        exit(1)

    directories = parse_file(DIRECTORIES_FILE)

    if DUMMY_DIR in directories:
        print(f"Error: {DIRECTORIES_FILE} still contains dummy value '{DUMMY_DIR}'. "
              "Please replace with real directories.")
        exit(1)

    print(f"Reading run numbers from {COLLECTION_FILE} of {len(directories)} directories.")
    with ThreadPoolExecutor(max_workers=MAX_WORKERS) as executor:
        run_futures = [executor.submit(get_run_number, d) for d in directories]
    runlist, run_numbers, kinds = [], [], set()
    for directory, future in zip(directories, run_futures):
        try:
            run_num, kind = future.result()
            run_numbers.append(run_num)
            kinds.add(kind)
            runlist.append(directory)
        except Exception as e:
            print(f" ✗ {directory}  —  {e}")
    duplicates = sorted({r for r in run_numbers if run_numbers.count(r) > 1})
    if duplicates:
        print(f"Error: runs {duplicates} appear in more than one directory.")
        exit(1)
    if not runlist:
        print("Error: no run numbers could be determined. Nothing to do.")
        exit(1)
    if len(kinds) != 1:
        print(f"Error: {DIRECTORIES_FILE} mixes data and MC jobs. "
              "Download them separately.")
        exit(1)
    is_mc = kinds.pop() == "mc"
    print(f"Input is {'Monte Carlo' if is_mc else 'data'}.")
    folder_suffix = MC_FOLDER_SUFFIX if is_mc else ""
    targets = [(filename, tag, folder + folder_suffix) for filename, tag, folder in _TARGETS]
    with open(RUN_NUMBERS_FILE, "w") as f:
        f.write(",".join(run_numbers) + "\n")
    print(f"Wrote {len(run_numbers)} run numbers to {RUN_NUMBERS_FILE}.\n")

    for _, _, folder in targets:
        os.makedirs(folder, exist_ok=True)

    target_desc = " + ".join(f for f, _, _ in targets)
    total_jobs  = len(runlist) * len(targets)
    print(f"Downloading {target_desc} for {len(runlist)} runs ({total_jobs} total files).\n")

    failed = []
    succeeded = []

    with ThreadPoolExecutor(max_workers=MAX_WORKERS) as executor:

        # ── Phase 1: submit all direct-download jobs ──────────────────────────
        # future → (run_path, run_num, filename, tag, folder)
        direct_futures = {}
        for run_path, run_num in zip(runlist, run_numbers):
            for filename, tag, folder in targets:
                f = executor.submit(download_file, run_path, run_num, filename, tag, folder)
                direct_futures[f] = (run_path, run_num, filename, tag, folder)

        # ── Phase 2: process completions; fan out sub-job downloads on failure ─
        # For each failed run that enters the merge path we track its sub-job
        # futures so we can collect them and submit hadd once they all finish.
        #
        # pending_merges: (run_num, tag, folder) → {
        #     "output":   str,          # final output path
        #     "futures":  set[Future],  # outstanding subjob futures
        #     "downloaded": [str],      # paths collected so far
        #     "errors":   [str],        # subjob error messages
        # }
        pending_merges = {}

        # future → (run_num, tag, folder)  for sub-job download futures
        subjob_futures = {}

        # future → (run_num, tag, folder)  for hadd futures
        hadd_futures = {}

        # Collect all futures we still need to wait on
        active = set(direct_futures)

        while active:
            done, active = set(), active  # we'll rebuild active below
            # as_completed on a snapshot; re-add unfinished ones each loop
            done_futures = []
            still_waiting = []
            for f in list(active):
                if f.done():
                    done_futures.append(f)
                else:
                    still_waiting.append(f)

            # If nothing finished yet, block until at least one does
            if not done_futures:
                for f in as_completed(still_waiting):
                    done_futures.append(f)
                    break
                still_waiting = [f for f in still_waiting if f not in done_futures]

            active = set(still_waiting)

            for f in done_futures:
                # ── direct download result ────────────────────────────────────
                if f in direct_futures:
                    run_path, run_num, filename, tag, folder = direct_futures.pop(f)
                    success, error = f.result()

                    if success:
                        print(f" ✓ {folder}/{tag}_{run_num}.root")
                        succeeded.append((tag, run_num, f"{folder}/{tag}_{run_num}.root"))
                        continue

                    if not TRY_MANUAL_MERGE_ON_FAILURE:
                        print(f" ✗ {folder}/{tag}_{run_num}.root  —  {error}")
                        failed.append(f"{folder}/{tag}_{run_num}.root")
                        continue

                    # Direct download failed — fan out sub-job downloads
                    print(f"   [fallback] Direct download failed for "
                          f"{tag}_{run_num}: {error}. Trying manual merge...")

                    try:
                        subdirs = alien_ls(run_path)
                    except Exception as e:
                        print(f" ✗ {folder}/{tag}_{run_num}.root  —  alien_ls failed: {e}")
                        failed.append(f"{folder}/{tag}_{run_num}.root")
                        continue

                    if not subdirs:
                        print(f" ✗ {folder}/{tag}_{run_num}.root  —  "
                              "alien_ls returned no subdirectories")
                        failed.append(f"{folder}/{tag}_{run_num}.root")
                        continue

                    tmp_dir     = f"{folder}/tmp_{tag}_{run_num}"
                    output_file = f"{folder}/{tag}_{run_num}.root"
                    os.makedirs(tmp_dir, exist_ok=True)

                    key = (run_num, tag, folder)
                    pending_merges[key] = {
                        "output":     output_file,
                        "futures":    set(),
                        "downloaded": [],
                        "errors":     [],
                        "tmp_dir":    tmp_dir,
                    }

                    for subdir in subdirs:
                        sf = executor.submit(
                            download_subjob,
                            run_path, subdir, run_num, filename, tag, tmp_dir,
                        )
                        subjob_futures[sf] = key
                        pending_merges[key]["futures"].add(sf)
                        active.add(sf)

                # ── sub-job download result ───────────────────────────────────
                elif f in subjob_futures:
                    key = subjob_futures.pop(f)
                    local_path, error = f.result()
                    merge = pending_merges[key]
                    merge["futures"].discard(f)

                    if local_path:
                        merge["downloaded"].append(local_path)
                    else:
                        merge["errors"].append(error)

                    # All sub-jobs for this run are done — submit hadd
                    if not merge["futures"]:
                        run_num, tag, folder = key
                        downloaded = merge["downloaded"]
                        errors     = merge["errors"]

                        if not downloaded:
                            print(f" ✗ {folder}/{tag}_{run_num}.root  —  "
                                  f"No sub-job files downloaded. "
                                  f"Errors: {'; '.join(errors)}")
                            failed.append(f"{folder}/{tag}_{run_num}.root")
                            shutil.rmtree(merge["tmp_dir"], ignore_errors=True)
                            del pending_merges[key]
                            continue

                        if errors:
                            print(f"   [merge {tag} {run_num}] "
                                  f"{len(downloaded)} files downloaded, "
                                  f"{len(errors)} sub-jobs failed: {'; '.join(errors)}")

                        hf = executor.submit(
                            run_hadd,
                            merge["output"], downloaded, run_num, tag, folder,
                        )
                        hadd_futures[hf] = key
                        active.add(hf)
                        del pending_merges[key]

                # ── hadd result ───────────────────────────────────────────────
                elif f in hadd_futures:
                    key = hadd_futures.pop(f)
                    run_num, tag, folder, success, error = f.result()
                    local_name = f"{folder}/{tag}_{run_num}.root"
                    if success:
                        print(f" ✓ {local_name}  (merged)")
                        succeeded.append((tag, run_num, local_name))
                    else:
                        print(f" ✗ {local_name}  —  {error}")
                        failed.append(local_name)

    print(f"\nDone. {total_jobs - len(failed)}/{total_jobs} succeeded.")
    if failed:
        print(f"Failed files: {failed}")

    if DOWNLOAD_AO2D:
        order = {run: i for i, run in enumerate(run_numbers)}
        ao2ds = sorted((order[run], os.path.abspath(path))
                       for tag, run, path in succeeded if tag == "AO2D")
        with open(AO2DS_FILE, "w") as f:
            f.writelines(f"{path}\n" for _, path in ao2ds)
        print(f"Wrote {len(ao2ds)} AO2D paths to {AO2DS_FILE}.")