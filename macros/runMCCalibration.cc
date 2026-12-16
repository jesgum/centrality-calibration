#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

// Dynamic axis ranges
constexpr double PercentileXMax = 0.01;     // profile x axis extends up to the boundary of the 0.01% most central in data...
constexpr double XRangeMargin = 1.1;        // ... plus 10%
constexpr double ProfileYHeadroom = 1.4;    // profile y axis up to 1.4 x the highest point, leaving room for the legend
constexpr double TrendRangeMargin = 0.1;    // trend plots: fraction of the spread of the values added below and above

// Output folder of the run-averaged MC calibration, read by uploadToCCDB.cc
constexpr const char* McDefaultDir = "../montecarlo";

// Highest point (content + error) of the filled profile bins up to xMax
double getProfileMax(const TProfile* prof, double xMax)
{
  double maxValue = 0.;
  const int lastBin = prof->GetXaxis()->FindBin(xMax);
  for (int bin = 1; bin <= lastBin; bin++) {
    if (prof->GetBinEntries(bin) > 0) {
      maxValue = std::max(maxValue, prof->GetBinContent(bin) + prof->GetBinError(bin));
    }
  }
  return maxValue;
}

// Set the y range of hData so that hData and hMC are visible in the given bins (the fitted runs)
void setTrendRange(TH1* hData, const TH1* hMC, const std::vector<int>& bins)
{
  if (bins.empty()) {
    return;
  }
  double minValue = std::numeric_limits<double>::max();
  double maxValue = std::numeric_limits<double>::lowest();
  for (const auto& bin : bins) {
    for (const auto& h : {static_cast<const TH1*>(hData), hMC}) {
      minValue = std::min(minValue, h->GetBinContent(bin));
      maxValue = std::max(maxValue, h->GetBinContent(bin));
    }
  }
  double margin = TrendRangeMargin * (maxValue - minValue);
  if (margin <= 0.) { // all values equal: use a margin relative to the value itself
    margin = TrendRangeMargin * (std::abs(maxValue) > 0. ? std::abs(maxValue) : 1.);
  }
  hData->SetMinimum(minValue - margin);
  hData->SetMaximum(maxValue + margin);
}

// Boundary on the x axis above which the requested percentile (in %) of the collisions lies,
// e.g. 0.1 gives the start of the 0.1% highest values. Percentiles are relative to the bins inside
// the axis range; prints a warning if under-/overflow exceed the requested percentile. Returns 0 if empty.
Double_t GetBoundaryForPercentile(TH1* histo, Double_t lPercentileRequested)
{
  const int nBins = histo->GetNbinsX();
  const double total = histo->Integral(1, nBins);
  const double underflow = histo->GetBinContent(0);
  const double overflow = histo->GetBinContent(nBins + 1);
  const bool isEmpty = total <= 0.;
  if (isEmpty || 100. * (underflow + overflow) / (total + underflow + overflow) > lPercentileRequested) {
    std::cerr << "WARNING: GetBoundaryForPercentile(" << histo->GetName() << ", " << lPercentileRequested << "%): "
              << "entries " << histo->GetEntries() << ", integral " << total
              << ", underflow " << underflow << ", overflow " << overflow
              << ", axis [" << histo->GetXaxis()->GetXmin() << ", " << histo->GetXaxis()->GetXmax() << "]" << std::endl;
  }
  if (isEmpty) {
    return 0.;
  }

  const double countDesired = (100. - lPercentileRequested) / 100. * total;
  double count = 0.;
  for (int bin = 1; bin <= nBins; bin++) {
    const double content = histo->GetBinContent(bin);
    if (content > 0. && count + content >= countDesired) {
      // interpolate linearly inside the bin
      const double proportion = (countDesired - count) / content;
      return histo->GetBinLowEdge(bin) + proportion * histo->GetBinWidth(bin);
    }
    count += content;
  }
  return histo->GetXaxis()->GetXmax();
}

// One estimator to calibrate
struct McEstimator {
  TString name; // estimator; 2D histogram is centrality-study/hNGlobalTracksVs<name>, outputs are mc/<name>_*
  bool enabled;
};

void runMCCalibrationForEstimator(const TString& estimator, const std::vector<int>& runs);

void runMCCalibration()
{
  gStyle->SetOptStat(0); // no stat boxes on the plots

  // Estimators to calibrate
  const bool doFT0C = true;
  const bool doFT0M = true;
  const bool doFT0MOuterA = true;
  const bool doFV0A = true;
  const bool doNMFT = true;

  // Read run numbers from file (written by download/download.py)
  const char* runNumbersFile = "../download/runNumbers.txt";
  std::ifstream file(runNumbersFile);
  if (!file.is_open()) {
    std::cerr << runNumbersFile << " not found, run download/download.py first. Stopping!" << std::endl;
    return;
  }
  std::string content;
  std::getline(file, content, '\0'); // read entire file

  std::vector<int> runs;
  std::stringstream ss(content);
  std::string token;
  while (std::getline(ss, token, ',')) {
    // strip whitespace
    token.erase(std::remove_if(token.begin(), token.end(), ::isspace), token.end());
    if (!token.empty()) {
      runs.push_back(std::stoi(token));
    }
  }
  if (runs.empty()) {
    std::cerr << "No run numbers in " << runNumbersFile << ". Stopping!" << std::endl;
    return;
  }

  const std::vector<McEstimator> estimators = {
    {"FT0C", doFT0C},
    {"FT0M", doFT0M},
    {"FT0MOuterA", doFT0MOuterA},
    {"FV0A", doFV0A},
    {"NMFTTracks", doNMFT}};

  for (const auto& estimator : estimators) {
    if (!estimator.enabled) {
      std::cout << "Skipping " << estimator.name << " (disabled)" << std::endl;
      continue;
    }
    std::cout << "===== Estimator: " << estimator.name << " =====" << std::endl;
    runMCCalibrationForEstimator(estimator.name, runs);
  }
}

void runMCCalibrationForEstimator(const TString& estimator, const std::vector<int>& runs)
{
  const char* name2DHist = estimator.Data();
  const int nRuns = runs.size();
  cout<<"Processing "<<nRuns<<" runs..."<<endl;

  // Names include the estimator so that consecutive estimators do not replace each other's objects
  TH1F *hA = new TH1F(Form("hA_%s", estimator.Data()), "", nRuns, 0, nRuns);
  TH1F *hB = new TH1F(Form("hB_%s", estimator.Data()), "", nRuns, 0, nRuns);
  TH1F *hC = new TH1F(Form("hC_%s", estimator.Data()), "", nRuns, 0, nRuns);
  TH1F *hAmc = new TH1F(Form("hAmc_%s", estimator.Data()), "", nRuns, 0, nRuns);
  TH1F *hBmc = new TH1F(Form("hBmc_%s", estimator.Data()), "", nRuns, 0, nRuns);
  TH1F *hCmc = new TH1F(Form("hCmc_%s", estimator.Data()), "", nRuns, 0, nRuns);

  TCanvas *c1 = new TCanvas(Form("c1_%s", estimator.Data()),"",800,600);
  c1->SetTicks(1,1);
  c1->SetTopMargin(0.02);
  c1->SetBottomMargin(0.15);
  c1->SetLeftMargin(0.16);
  c1->SetRightMargin(0.04);
  c1->SetFrameFillStyle(0);
  c1->SetFillStyle(0);
  
  int dataFiles = 0;
  int mcFiles = 0;
  std::vector<int> fittedBins; // bins of hA, ..., hCmc that are filled (runs not skipped)

  for(int ii=0; ii<nRuns; ii++){
    TString filenameData = Form("../ARs/AR_%d.root", runs[ii]);
    TString filenameMC = Form("../ARs_mc/AR_%d.root", runs[ii]);
    TFile *fileData = new TFile(filenameData.Data(), "READ");
    TFile *fileMC = new TFile(filenameMC.Data(), "READ");
    
    if (!fileData || fileData->IsZombie() || fileData == nullptr) {
      cout<<"PROBLEM with fileData"<<endl;
    }
    if (!fileMC || fileMC->IsZombie() || fileMC == nullptr) {
      cout<<"PROBLEM with fileMC"<<endl;
    }

    int runNumber = runs[ii];
    cout<<"Run: "<<runNumber<<endl;
    bool goodToGo = true;
    
    if(gSystem->AccessPathName(filenameData.Data())) {
      cout<<"No data file! "<<endl;
      goodToGo = false;
    }else{
      dataFiles++;
    }
    
    if(gSystem->AccessPathName(filenameMC.Data())) {
      cout<<"No MC file! "<<endl;
      goodToGo = false;
    }else{
      mcFiles++;
    }
    if(!goodToGo){
      cout<<"-~> SKIPPED <~-"<<endl; 
      continue;
    }

    
    TH2F *h2dData = (TH2F*) fileData->Get(Form("centrality-study/hNGlobalTracksVs%s", name2DHist));
    if(!h2dData || h2dData == nullptr){
      cout<<"PROBLEM with h2dData"<<endl;
    }
    h2dData->SetName(Form("h2dData_%i", runNumber));
    TH2F *h2dMC = (TH2F*) fileMC->Get(Form("centrality-study/hNGlobalTracksVs%s", name2DHist));
    if(!h2dMC || h2dMC == nullptr){
      cout<<"PROBLEM with h2dMC"<<endl;
    }
    h2dMC->SetName(Form("h2dMC_%i", runNumber));
    
    TProfile *hProfData = h2dData->ProfileX(Form("hProfData_%i", runNumber));
    TProfile *hProfMC = h2dMC->ProfileX(Form("hProfMC_%i", runNumber));
    
    hProfData->SetLineColor(kBlack);
    hProfMC->SetLineColor(kRed);
    
    hProfData->GetYaxis()->SetTitle("Mean Nch");
    hProfData->GetXaxis()->SetTitle(Form("%s amplitude",estimator.Data()));
    hProfData->GetYaxis()->SetTitleSize(0.055);
    hProfData->GetXaxis()->SetTitleSize(0.055);
    hProfData->GetYaxis()->SetLabelSize(0.036);
    hProfData->GetXaxis()->SetLabelSize(0.036);

    hProfData->SetTitle("");
    hProfData->SetLineColor(kBlack);
    hProfData->SetMarkerColor(kBlack);

    // get the range in which the supercalibration is desirable
    // estimator distribution of the fitted data collisions: x projection of the data 2D histogram
    TH1D *hV0Mfine = h2dData->ProjectionX(Form("hRangeData_%s_%i", estimator.Data(), runNumber));

    Double_t lFitRangeMax = GetBoundaryForPercentile(hV0Mfine, 0.1);
    cout<<"Fit range max estimated from histogram: "<<lFitRangeMax<<endl;

    Double_t lFitRangeMin = 0.015*GetBoundaryForPercentile(hV0Mfine, 0.01);
    if(lFitRangeMax<10000) lFitRangeMin = 0.02*GetBoundaryForPercentile(hV0Mfine, 0.01);

    cout<<"Fit range min estimated from histogram: "<<lFitRangeMin<<endl;

    if (!std::isfinite(lFitRangeMax) || !std::isfinite(lFitRangeMin) || lFitRangeMax <= lFitRangeMin) {
      std::cerr << "WARNING: no valid fit range for " << estimator << " in run " << runNumber
                << " (min " << lFitRangeMin << ", max " << lFitRangeMax << "), skipping run" << std::endl;
      fileData->Close();
      fileMC->Close();
      continue;
    }

    // axis ranges from the data: x up to just beyond the most central collisions, y up to the highest profile point
    const double xMax = XRangeMargin * GetBoundaryForPercentile(hV0Mfine, PercentileXMax);
    const double yMax = ProfileYHeadroom * std::max(getProfileMax(hProfData, xMax), getProfileMax(hProfMC, xMax));
    hProfData->GetXaxis()->SetRangeUser(0.0, xMax);
    hProfData->SetMinimum(0.0);
    hProfData->SetMaximum(yMax);

    hProfData->Draw();
    hProfMC->Draw("same");
    hProfData->Draw("same");

    // perform supercalibration
    TF1 *f1 = new TF1("f1", "[0] + [1]*TMath::Power(x,[2])", lFitRangeMin,lFitRangeMax);
    TF1 *f1mc = new TF1("f1mc", "[0] + [1]*TMath::Power(x,[2])", lFitRangeMin,lFitRangeMax);
    
    f1->SetParameter(0, 0);
    f1->SetParameter(1, 3000./lFitRangeMax);
    f1->SetParameter(2, 1.0);
    f1mc->SetParameter(0, 0);
    f1mc->SetParameter(1, 3000./lFitRangeMax);
    f1mc->SetParameter(2, 1.0);
    
    hProfData->Fit("f1", "REM0");
    hProfMC->Fit("f1mc", "REM0");
    
    f1->SetLineStyle(2);
    f1->SetLineColor(kGray+1);
    f1mc->SetLineStyle(2);
    f1mc->SetLineColor(kRed);
    
    f1->Draw("same");
    f1mc->Draw("same");
    
    //data boundary for 1%
    double xBoundFor1 = GetBoundaryForPercentile(hV0Mfine, 1);
    
    TLegend *leg3 = new TLegend(0.20, 0.76, 0.656, 0.939);
    leg3->SetBorderSize(0);
    leg3->SetFillStyle(0);
    leg3->SetNColumns(1);
    leg3->SetColumnSeparation(0.001);
    leg3->AddEntry(hProfData, Form("Real Data, %i", runNumber), "l");
    leg3->AddEntry(hProfMC, Form("Monte Carlo, %i", runNumber), "l");
    leg3->AddEntry(f1, Form("data fit: %.2f + %.3f#times(%s)^{%.3f}", f1->GetParameter(0), f1->GetParameter(1), estimator.Data(), f1->GetParameter(2)), "l");
    leg3->AddEntry(f1mc, Form("mc fit: %.2f + %.3f#times(%s)^{%.3f}", f1mc->GetParameter(0), f1mc->GetParameter(1), estimator.Data(), f1mc->GetParameter(2)), "l");
    leg3->AddEntry((TObject*)0x0, Form("1%% boundary in data: %.1f", xBoundFor1), "");
    leg3->Draw();
    c1->SaveAs(Form("mc/%s_superCalib_%i.pdf", estimator.Data(), runNumber));
    
    hA -> SetBinContent(ii+1, f1->GetParameter(0));
    hB -> SetBinContent(ii+1, f1->GetParameter(1));
    hC -> SetBinContent(ii+1, f1->GetParameter(2));
    hAmc -> SetBinContent(ii+1, f1mc->GetParameter(0));
    hBmc -> SetBinContent(ii+1, f1mc->GetParameter(1));
    hCmc -> SetBinContent(ii+1, f1mc->GetParameter(2));
    fittedBins.push_back(ii+1);

    TFile *mcCalibFile = new TFile(Form("mc/%s_mcCalib_%i.root",estimator.Data(), runNumber), "RECREATE");
    //return pow(((pars[0] + pars[1] * pow(x, pars[2])) - pars[3]) / pars[4], 1.0f / pars[5]);
    TFormula *f1scale = new TFormula("f1scale", "TMath::Power((([0]+[1]*TMath::Power(x,[2]))-[3])/[4],1.0/[5])");
    // correct order: 0, 1, 2: are from monte carlo!
    // correct order: 3, 4, 5: are from real data!
    
    f1scale->SetParameter(0,f1mc->GetParameter(0));
    f1scale->SetParameter(1,f1mc->GetParameter(1));
    f1scale->SetParameter(2,f1mc->GetParameter(2));
    f1scale->SetParameter(3,f1->GetParameter(0));
    f1scale->SetParameter(4,f1->GetParameter(1));
    f1scale->SetParameter(5,f1->GetParameter(2));
    
    f1scale->Write();
    mcCalibFile->Write();
    mcCalibFile->Close();
    fileData->Close();
    fileMC->Close();
  }
  
  
  cout<<"n runs "<<nRuns<<" data files "<<dataFiles<<" MC files "<<mcFiles<<endl;
  
  // trending of supercalibration
  
  TCanvas *c5 = new TCanvas(Form("c5_%s", estimator.Data()),"c5",1200,1000);
  c5->SetFrameFillStyle(0);
  c5->SetFillStyle(0);
  c5->Divide(1,3);
  c5->cd(1)->SetPad(0, 0.0, 1, 0.4);
  c5->cd(2)->SetPad(0, 0.4, 1, 0.7);
  c5->cd(3)->SetPad(0, 0.7, 1, 1.0);
  
  c5->cd(1)->SetTicks(1,1);
  c5->cd(1)->SetTopMargin(0.002);
  c5->cd(1)->SetBottomMargin(0.24);
  c5->cd(1)->SetLeftMargin(0.13);
  c5->cd(1)->SetRightMargin(0.04);
  c5->cd(1)->SetFrameFillStyle(0);
  c5->cd(1)->SetFillStyle(0);
  
  c5->cd(2)->SetTicks(1,1);
  c5->cd(2)->SetTopMargin(0.002);
  c5->cd(2)->SetBottomMargin(0.002);
  c5->cd(2)->SetLeftMargin(0.13);
  c5->cd(2)->SetRightMargin(0.04);
  c5->cd(2)->SetFrameFillStyle(0);
  c5->cd(2)->SetFillStyle(0);
  
  c5->cd(3)->SetTicks(1,1);
  c5->cd(3)->SetTopMargin(0.022);
  c5->cd(3)->SetBottomMargin(0.002);
  c5->cd(3)->SetLeftMargin(0.13);
  c5->cd(3)->SetRightMargin(0.04);
  c5->cd(3)->SetFrameFillStyle(0);
  c5->cd(3)->SetFillStyle(0);
  
  float factorScale = 1.333;
  
  hA->GetYaxis()->SetTitleSize(0.055);
  hA->GetXaxis()->SetTitleSize(0.055);
  hA->GetYaxis()->SetLabelSize(0.036);
  hA->GetXaxis()->SetLabelSize(0.05);
  hB->GetYaxis()->SetTitleSize(0.055*factorScale);
  hB->GetXaxis()->SetTitleSize(0.055*factorScale);
  hB->GetYaxis()->SetLabelSize(0.036*factorScale);
  hB->GetXaxis()->SetLabelSize(0.036*factorScale);
  hC->GetYaxis()->SetTitleSize(0.055*factorScale);
  hC->GetXaxis()->SetTitleSize(0.055*factorScale);
  hC->GetYaxis()->SetLabelSize(0.036*factorScale);
  hC->GetXaxis()->SetLabelSize(0.036*factorScale);
  hA->LabelsOption("v");
  
  for(int ii=0; ii<nRuns; ii++){
    hA->GetXaxis()->SetBinLabel(ii+1, Form("%i", runs[ii]));
    hB->GetXaxis()->SetBinLabel(ii+1, Form("%i", runs[ii]));
    hC->GetXaxis()->SetBinLabel(ii+1, Form("%i", runs[ii]));
  }
  
  hA->SetLineColor(kBlack);
  hB->SetLineColor(kBlack);
  hC->SetLineColor(kBlack);
  hAmc->SetLineColor(kRed+1);
  hBmc->SetLineColor(kRed+1);
  hCmc->SetLineColor(kRed+1);
  setTrendRange(hA, hAmc, fittedBins);
  setTrendRange(hB, hBmc, fittedBins);
  setTrendRange(hC, hCmc, fittedBins);
  
  hA->GetYaxis()->SetTitle("A");
  hB->GetYaxis()->SetTitle("B");
  hC->GetYaxis()->SetTitle("C");
  
  TLegend *leg2a = new TLegend(0.609, 0.78, 0.81, 0.918);
  leg2a->SetBorderSize(0);
  leg2a->SetFillStyle(0);
  leg2a->AddEntry(hA, "Data", "l");
  leg2a->AddEntry(hAmc, "Monte Carlo", "l");
  
  c5->cd(1);
  hA->Draw();
  hAmc->Draw("same");
  leg2a->Draw();
  c5->cd(2);
  hB->Draw();
  hBmc->Draw("same");
  leg2a->Draw();
  c5->cd(3);
  hC->Draw();
  hCmc->Draw("same");
  leg2a->Draw();
  
  cout<<"calculating averages ...." <<endl;
  float avA = 0.0f, avB = 0.0f, avC = 0.0f;
  float avAmc = 0.0f, avBmc = 0.0f, avCmc = 0.0f;
  
  if (fittedBins.empty()) {
    std::cerr << "No runs fitted for " << estimator << ", not writing " << McDefaultDir << "/" << estimator << "_mcCalibDefault.root" << std::endl;
    return;
  }

  // average over the fitted runs only (skipped runs have empty bins)
  for (const auto& ib : fittedBins) {
    avA += hA->GetBinContent(ib);
    avB += hB->GetBinContent(ib);
    avC += hC->GetBinContent(ib);
    avAmc += hAmc->GetBinContent(ib);
    avBmc += hBmc->GetBinContent(ib);
    avCmc += hCmc->GetBinContent(ib);
  }

  const double nFitted = static_cast<double>(fittedBins.size());
  avA /= nFitted;
  avB /= nFitted;
  avC /= nFitted;
  avAmc /= nFitted;
  avBmc /= nFitted;
  avCmc /= nFitted;
  cout<<"averaged over "<<fittedBins.size()<<" of "<<nRuns<<" runs"<<endl;

  // the run average is read by uploadToCCDB.cc from montecarlo/
  gSystem->mkdir(McDefaultDir, kTRUE);
  TFile *mcCalibFileDefault = new TFile(Form("%s/%s_mcCalibDefault.root", McDefaultDir, estimator.Data()), "RECREATE");
  //return pow(((pars[0] + pars[1] * pow(x, pars[2])) - pars[3]) / pars[4], 1.0f / pars[5]);
  TFormula *f1scaleDefault = new TFormula("f1scaleDefault", "TMath::Power((([0]+[1]*TMath::Power(x,[2]))-[3])/[4],1.0/[5])");
  // correct order: 0, 1, 2: are from monte carlo!
  // correct order: 3, 4, 5: are from real data!
  
  f1scaleDefault->SetParameter(0,avAmc);
  f1scaleDefault->SetParameter(1,avBmc);
  f1scaleDefault->SetParameter(2,avCmc);
  f1scaleDefault->SetParameter(3,avA);
  f1scaleDefault->SetParameter(4,avB);
  f1scaleDefault->SetParameter(5,avC);
  f1scaleDefault->Write();
  mcCalibFileDefault->Write();
  mcCalibFileDefault->Close();
  
  c5->SaveAs(Form("%s_monteCarloFitTrend.pdf", estimator.Data()));
  c5->SaveAs(Form("%s_monteCarloFitTrend.root", estimator.Data()));
}

