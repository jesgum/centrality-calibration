// Copyright 2019-2020 CERN and copyright holders of ALICE O2.
// See https://alice-o2.web.cern.ch/copyright for details of the copyright holders.
// All rights not expressly granted are reserved.
//
// This software is distributed under the terms of the GNU General Public
// License v3 (GPL Version 3), copied verbatim in the file "COPYING".
//
// In applying this license CERN does not waive the privileges and immunities
// granted to it by virtue of its status as an Intergovernmental Organization
// or submit itself to any jurisdiction.
//
/// \file drawUltraCentral.cc
/// \brief Draw the ultra-central percentile boundaries on top of the data and Glauber fit
/// \author ALICE

#include <TCanvas.h>
#include <TFile.h>
#include <TH1.h>
#include <TLatex.h>
#include <TLine.h>
#include <TString.h>
#include <TStyle.h>

#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

/// @brief returns the value X such that percentileRequested% of the entries lie above X
double getBoundaryForPercentile(const TH1* histo, double percentileRequested)
{
  if (!histo || histo->GetEntries() <= 0) {
    return 0.0;
  }

  constexpr double MaxPercentile = 100.0;
  const double percentile = MaxPercentile - percentileRequested;
  const int nBins = histo->GetNbinsX();
  const double total = histo->Integral();
  const double countDesired = percentile * total / MaxPercentile;
  double count = 0.0;

  for (int iBin = 1; iBin <= nBins; iBin++) {
    const double prevCount = count;
    count += histo->GetBinContent(iBin);
    if (count >= countDesired) {
      const double leftPercentile = MaxPercentile * prevCount / total;
      const double rightPercentile = MaxPercentile * count / total;
      const double proportion = (rightPercentile > leftPercentile) ? (percentile - leftPercentile) / (rightPercentile - leftPercentile) : 0.0;
      return histo->GetBinLowEdge(iBin) + proportion * histo->GetBinWidth(iBin);
    }
  }
  return histo->GetBinLowEdge(nBins + 1); // fallback: top edge of last bin
}

/// @brief draw the ultra-central boundaries for the output of runUltraCentralCalibration.cc
/// @param lInputFileName Glauber fit file (as passed to runUltraCentralCalibration.cc); the matching *_calibration_*_ultrafine.root file is read
/// @param lXaxisTitle x-axis title (estimator)
/// @param globalNormalisation whether the calibration was done with global normalisation (variant 1)
void drawUltraCentral(TString lInputFileName = "../results/AR_544122_glauberNBD_ancestorMode2_fixedK_fixedMu_hFT0C_BCs.root",
                      TString lXaxisTitle = "FT0C Amplitude",
                      Bool_t globalNormalisation = kFALSE)
{
  gStyle->SetOptStat(0);

  TString calibFileName = lInputFileName;
  calibFileName.ReplaceAll("glauberNBD", "calibration");
  const char* mode = globalNormalisation ? "_var1" : "";
  calibFileName.ReplaceAll(".root", Form("%s_ultrafine.root", mode));

  std::unique_ptr<TFile> infile(TFile::Open(calibFileName.Data(), "READ"));
  if (!infile || infile->IsZombie()) {
    std::cerr << "Could not open " << calibFileName << std::endl;
    return;
  }

  TH1* hData = infile->Get<TH1>("hData");
  TH1* hStitched = infile->Get<TH1>("hStitched");
  TH1* hGlauber = infile->Get<TH1>("hGlauber");
  if (!hData || !hStitched || !hGlauber) {
    std::cerr << "hData, hStitched or hGlauber not found in " << calibFileName << std::endl;
    return;
  }

  // Boundaries from the stitched (data + Glauber fit below the anchor point) histogram
  const std::vector<double> centBins = {0.001, 0.005, 0.01, 0.1, 1};
  std::vector<double> boundaries;
  for (const auto& centBin : centBins) {
    boundaries.push_back(getBoundaryForPercentile(hStitched, centBin));
  }

  // Stack canvas: deleting it at the end of the function also deletes the primitives
  // created below with DrawLine/DrawLatex (they are owned by the pad via kCanDelete)
  TCanvas canv("canv", "", 800, 600);
  canv.SetLogy();
  canv.SetBottomMargin(0.13);
  canv.SetLeftMargin(0.12);

  hData->SetTitle("");
  hData->GetXaxis()->SetTitle(Form("%s (a.u.)", lXaxisTitle.Data()));
  hData->GetYaxis()->SetTitle("Counts");
  hData->SetLineColor(kBlack);
  hData->Draw("hist");
  hGlauber->SetLineColor(kRed);
  hGlauber->Draw("hist same");

  constexpr double LineYMin = 0.5;
  constexpr double LineYMax = 100.;
  constexpr double LabelSize = 0.03;
  constexpr double LabelOffsetFraction = 0.005; // horizontal gap between line and label, as fraction of the x range
  const double labelOffset = LabelOffsetFraction * (hData->GetXaxis()->GetXmax() - hData->GetXaxis()->GetXmin());
  constexpr double MaxLengthFactor = 2.; // longest (1%) line is this many times the shortest (0.001%) on the log axis
  constexpr short AlignLeftCentre = 12;
  constexpr short AlignRightCentre = 32;

  // Style templates; DrawLine/DrawLatex draw pad-owned copies
  TLine line;
  line.SetLineColor(kGray);
  line.SetLineStyle(kDashed);
  TLatex label;
  label.SetTextSize(LabelSize);
  label.SetTextAlign(AlignLeftCentre);
  label.SetTextColor(kBlack);

  const size_t nLines = boundaries.size();
  for (size_t i = 0; i < nLines; ++i) {
    // Stagger the line tops so the labels don't overlap: log-length grows linearly from 1x to MaxLengthFactor x
    const double lengthFactor = (nLines > 1) ? 1. + (MaxLengthFactor - 1.) * i / (nLines - 1) : 1.;
    const double lineTop = LineYMin * std::pow(LineYMax / LineYMin, lengthFactor);
    line.DrawLine(boundaries[i], LineYMin, boundaries[i], lineTop);
    // Horizontal label to the right of the line top; the staggered tops keep neighbouring labels apart
    label.DrawLatex(boundaries[i] + labelOffset, lineTop, Form("%g%%", centBins[i]));
  }

  // Top-right corner: position of the 1% boundary and, below it, BC- or collision-based
  TLatex cornerText;
  cornerText.SetNDC();
  cornerText.SetTextFont(42); // regular (not bold) Helvetica
  cornerText.SetTextSize(LabelSize);
  cornerText.SetTextAlign(AlignRightCentre);
  constexpr double CornerX = 0.88;
  constexpr double CornerYTop = 0.85;
  constexpr double CornerYBottom = 0.80;
  constexpr double OnePercent = 1.;
  for (size_t i = 0; i < nLines; ++i) {
    if (centBins[i] == OnePercent) {
      cornerText.DrawLatexNDC(CornerX, CornerYTop, Form("1%% boundary: %.0f", boundaries[i]));
    }
  }
  if (lInputFileName.Contains("_BCs")) {
    cornerText.DrawLatexNDC(CornerX, CornerYBottom, "BC based");
  } else if (lInputFileName.Contains("_Collisions")) {
    cornerText.DrawLatexNDC(CornerX, CornerYBottom, "Collision based");
  }

  TString exportName = calibFileName;
  exportName.ReplaceAll("calibration", "ultraCentralPlot");
  exportName.ReplaceAll(".root", ".pdf");
  canv.SaveAs(exportName.Data());
}
