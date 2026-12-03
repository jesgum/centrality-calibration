#!/bin/bash
counter=0

input_file="../download/runNumbers.txt"
IFS=',' read -ra run_numbers < "$input_file"
max_jobs=140

mkdir -p ../logs
mkdir -p ../results

for file in "${run_numbers[@]}"; do
  file=$(echo $file | tr -d '[:space:]')
  while [ $(ls jobLock_Analysis_* | wc -l) -gt ${max_jobs} ]; do
    echo "Sleeping. At counter: ${counter}..."
    sleep 5
  done

  echo "[Starting processing run: ${file}]"
  screen -d -m -L -Logfile ../logs/log_analysis_${file}_FT0C_0.txt ./../scripts/analyse.sh ${file} hFT0C_BCs 0
  screen -d -m -L -Logfile ../logs/log_analysis_${file}_FT0C_2.txt ./../scripts/analyse.sh ${file} hFT0C_BCs 2
  screen -d -m -L -Logfile ../logs/log_analysis_${file}_FT0MOuterA_2.txt ./../scripts/analyse.sh ${file} hFT0MOuterA_BCs 2
  screen -d -m -L -Logfile ../logs/log_analysis_${file}_FT0M_2.txt ./../scripts/analyse.sh ${file} hFT0M_BCs 2
  screen -d -m -L -Logfile ../logs/log_analysis_${file}_FV0A_2.txt ./../scripts/analyse.sh ${file} hFV0A_BCs 2
  screen -d -m -L -Logfile ../logs/log_analysis_${file}_NMFTTracks_2.txt ./../scripts/analyse.sh ${file} hNMFTTracks 2
  screen -d -m -L -Logfile ../logs/log_analysis_${file}_NGlobalTracks_2.txt ./../scripts/analyse.sh ${file} hNGlobalTracks 2
  sleep 0.1
  let counter=counter+1
done
