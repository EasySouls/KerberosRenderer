# Benchmark baselines

Save a known-good `runs.csv` here (for example
`Benchmarks/baselines/thesis-baseline-runs.csv`) and compare later runs with:

```powershell
.\Scripts\Benchmark\Run-Benchmark.ps1 `
  -Config Benchmarks\configs\thesis-baseline.json `
  -Compare Benchmarks\baselines\thesis-baseline-runs.csv
```

The comparison matches rows by `run_id` and reports deltas for CPU/GPU frame
time and the main GPU passes. Keep the matching `manifest.json` beside the
baseline when the numbers are used in the thesis.
