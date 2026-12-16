# Centrality calibration
## Requirements
- O2Physics environment (e.g. `alienv enter O2Physics/latest`): the macros use `multGlauberNBDFitter`, `multCalibrator` and the CCDB API
- Valid AliEn token (`alien-token-init`) for downloading
- `screen` for running the Glauber fits in parallel
- Run the shell scripts from `scripts/` and the ROOT macros from `macros/` (all paths are relative, e.g. `../results`)

## Layout
| Directory | Content |
| --- | --- |
| `ARs/` | Downloaded `AnalysisResults.root` of data, one file per run (`AR_<run>.root`) |
| `ARs_mc/` | Same for Monte Carlo (used by `runMCCalibration.cc`) |
| `montecarlo/` | Run-averaged MC calibration per estimator (`<estimator>_mcCalibDefault.root`), written by `runMCCalibration.cc`, read by `uploadToCCDB.cc` |
| `results/` | Glauber fits (`*_glauberNBD_*.root`), calibrations (`*_calibration_*.root`) and summary plots (`*_summaryPlot_*.pdf`) |
| `logs/` | Logs of the Glauber fit jobs |
| `download/` | Download script for the HY output with its input (`directories.txt`) and the generated run list (`runNumbers.txt`) |
| `macros/` | ROOT macros |
| `scripts/` | Shell scripts driving the macros |
| `basehistos/` | (Npart, Ncoll) correlations used by the Glauber fit, one file per collision system (`basehistos_<system>.root`, default `basehistos_Pb_Pb.root`) |

## 1. Select runs
- Copy the HY output directories (run by run) from the 'submitted jobs' tab and paste them (comma separated) in `download/directories.txt`
- The run numbers are read from each directory's `analysis.xml` during the download and written to `download/runNumbers.txt`, which the later steps use

## 2. Download
- Download the HY output with `python3 download/download.py` (works from any directory); the files end up in `ARs/AR_<run>.root`
- Data or Monte Carlo is recognised from the input files (`/alice/data/` or `/alice/sim/`, following chained trains); MC goes to `ARs_mc/` (and `AO2Ds_mc/`) instead. Download data and MC separately: a `directories.txt` that mixes them is refused
- Settings at the top of `download/download.py`: number of parallel jobs (`MAX_WORKERS`), which files to download (`AnalysisResults.root` and/or `AO2D.root`)
- If the HY merge failed for a run, the subjob outputs are downloaded and merged locally with `hadd` (`TRY_MANUAL_MERGE_ON_FAILURE`)

## 3. Glauber fits
- Run all Glauber + NBD fits with `cd scripts && ./run_analyse_all.sh`
- Each run/estimator/ancestor-mode combination is started as a detached `screen` session running `analyse.sh` -> `macros/runGlauFit.cc`
- Select the estimators (e.g. `hFT0C_BCs`, `hFT0M_BCs`, `hNGlobalTracks`) and ancestor modes in `run_analyse_all.sh`; set the number of parallel jobs with `max_jobs` (default 18)
- Running jobs are tracked by `jobLock_Analysis_*` files in `scripts/`; the job is done when they are gone
- Output: `results/AR_<run>_glauberNBD_ancestorMode<N>_fixedK_fixedMu_<histogram>.root`
- Very time consuming (~hrs)

## 4. Calibration
- Run `cd scripts && ./do_calibrations.sh`
- Select the Glauber fit files to calibrate with `FILES`, the anchor point with `ANCHOR` (default 90%) and the normalisation with `GLOBAL_NORM`
  - `kFALSE`: Glauber fit scaled to the data locally around the anchor point (default)
  - `kTRUE`: global normalisation (variant 1, output gets the suffix `_var1`)
- For each file, `macros/runCalibration.cc` stitches the Glauber fit below the anchor point to the data and computes the calibration with the standard Pb-Pb percentile boundaries
- `macros/drawSummaryPlots.cc` draws a summary plot per run
- Output: `results/AR_<run>_calibration_*.root` and `results/AR_<run>_summaryPlot_*.pdf`
- Optional: check the anchor point stability across runs/fills with `macros/drawAnchorPointStability.cc` (run-to-fill map set in the macro)

## 5. Upload to CCDB
- Run `cd macros && root -q -b uploadToCCDB.cc`
- Settings at the top of the macro: CCDB path, author, description, which estimators to upload, and whether to include the Monte Carlo calibration
- For safety `doUploadToCCDB` is `false` by default; with `doSaveForInspection` the list that would be uploaded is written to `CCDB-content-<run>.root` for inspection
- Each run is uploaded with the validity of the run (start/end of run from `RCT/Info/RunInformation`, with a small safety margin)

### Adding the Monte Carlo calibration later
When the data calibration is already in the CCDB and the MC becomes available later:
1. Download the MC (`download/download.py`, goes to `ARs_mc/`) and run `macros/runMCCalibration.cc`, which writes `montecarlo/<estimator>_mcCalibDefault.root`
2. In `uploadToCCDB.cc` set `uploadMonteCarlo = true` and `updateExistingObject = true` (`ccdbSourcePath` is the path of the object to update, default `Centrality/Estimators`)
3. Run `cd macros && root -q -b uploadToCCDB.cc`: for each run the current object is fetched, the `PYTHIA-<estimator>` formulas are added (existing ones with the same name are replaced), and it is uploaded to `ccdbPath` with the original validity and description. The data calibrations are taken unchanged from the current object
4. Check the `CCDB-content-<run>.root` files before setting `doUploadToCCDB = true`

## Ultra-central calibration (optional)
- Same workflow, but the calibration uses uniform 0.001% percentile bins instead of the standard Pb-Pb boundaries
- Requires a `multCalibrator` (O2Physics `Common/Tools/Multiplicity`) without the fixed 1000-bin arrays in `GetCalibrationHistogram`/`ResetPrecisionHistogram`
- Done by `macros/runUltraCentralCalibration.cc` (same arguments as `runCalibration.cc`); output files get the suffix `_ultrafine`
- Set `ultrafine=kTRUE` in `scripts/do_calibrations.sh` to use it (also makes `drawSummaryPlots.cc` read the `_ultrafine` files)

## Other macros
- `macros/runMCCalibration.cc`: data/MC mapping of the estimator vs. global tracks, run with `cd macros && root -q -b runMCCalibration.cc`
  - Runs over FT0C, FT0M, FT0MOuterA, FV0A and NMFTTracks; enable/disable each with the flags at the top of `runMCCalibration()` (`doFT0C`, `doFT0M`, `doFT0MOuterA`, `doFV0A`, `doNMFT`)
  - Run numbers are read from `download/runNumbers.txt`; reads data from `../ARs/AR_<run>.root` and MC from `../ARs_mc/AR_<run>.root` (runs missing either file are skipped)
  - Output in `macros/mc/`: `<estimator>_superCalib_<run>.pdf` and `<estimator>_mcCalib_<run>.root`; trend plots `<estimator>_monteCarloFitTrend.pdf/.root` in `macros/`
  - The run average is written to `montecarlo/<estimator>_mcCalibDefault.root`, where the Monte Carlo calibration in `uploadToCCDB.cc` reads it from
- `macros/downloadCCDB.cc`: download the current centrality (`Centrality/Estimators`) and vertex-z (`Centrality/Calibration`) objects per run to `centrality-run-<run>.root` / `vertexz-run-<run>.root`
- `macros/performSurgery.cc`: add new calibration histograms to the downloaded `centrality-run-<run>.root` objects without redoing the other estimators
- The run lists of `downloadCCDB.cc` and `performSurgery.cc` are set in the macros themselves, not in `download/runNumbers.txt`
