#!/bin/bash

echo "Will now run all relevant calibrations"

# files=$(ls ../results/*glauberNBD*.root)
files=$(ls ../results/*glauberNBD_ancestorMode2_fixedK_fixedMu_hFT0C_BCs.root)
# files=$(ls ../results/*glauberNBD_ancestorMode2_fixedK_fixedMu_hFT0C_Collisions.root)

run="111111"
est="FT0A Amplitude"
anchor=90
global_norm=kFALSE
ultrafine=kFALSE

if [ "${ultrafine}" = "kTRUE" ]; then
  calib_macro=runUltraCentralCalibration.cc
else
  calib_macro=runCalibration.cc
fi

for file in ${files}; do
  echo "Processing file ${file}"
  base=$(basename "$file" .root)
  run=$(echo "$base" | sed 's/AR_\([0-9]*\)_.*/\1/')
  if echo "$base" | grep -q '_BCs$'; then
    hist_type=$(echo "$base" | sed 's/.*_fixedMu_h\(.*\)_BCs/\1/')
    est="${hist_type} Amplitude"
  else
    hist_type=$(echo "$base" | sed 's/.*_fixedMu_hN\(.*\)/\1/')
    est="$hist_type"
  fi

  root.exe -q -b "../macros/${calib_macro}(\"${file}\",${anchor},${global_norm})"
  root.exe -q -b "../macros/drawSummaryPlots.cc(\"${file}\",\"${run}\",\"${est}\",${global_norm},${ultrafine})"
  if [ "${ultrafine}" = "kTRUE" ]; then
    root.exe -q -b "../macros/drawUltraCentral.cc(\"${file}\",\"${est}\",${global_norm})"
  fi
done
