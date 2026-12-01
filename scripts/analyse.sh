#!/bin/bash
touch jobLock_Analysis_${1}_${2}_${3}
root.exe -q -b ../macros/runGlauFit.cc\(\"../ARs/AR_${1}.root\",500,\"${2}\",${3}\)
rm jobLock_Analysis_${1}_${2}_${3}
