$ErrorActionPreference = "Stop"
Set-Location (Split-Path -Parent $PSScriptRoot)
$cli = ".\build\Release\continuous_render_cli.exe"

$inst = (& $cli instances) | ConvertFrom-Json
foreach ($i in $inst.instances) { & $cli stop $i.pid | Out-Null }
Start-Sleep -Milliseconds 250

$start = (& $cli start) | ConvertFrom-Json
$p = $start.pid
Start-Sleep -Milliseconds 400
& $cli set $p pacer unlocked | Out-Null
& $cli set $p vsync off | Out-Null

$loads = @(1, 25, 50, 99, 150)
$kinds = @("alu", "ray_bw")

foreach ($kind in $kinds) {
  & $cli set $p load_kind $kind | Out-Null
  for ($w = 0; $w -lt 50; $w++) {
    Start-Sleep -Milliseconds 50
    $chk = (& $cli status $p) | ConvertFrom-Json
    if ($chk.load.calibrated -and -not $chk.load.calibrating) { break }
  }
  $cal = (& $cli status $p) | ConvertFrom-Json
  Write-Output ("=== KIND={0} calibrated={1} base_us={2} us_per_kiter={3} ===" -f $kind, $cal.load.calibrated, $cal.load.base_us, $cal.load.us_per_kiter)

  foreach ($pct in $loads) {
    & $cli set $p load_pct $pct | Out-Null

    & $cli set $p scenario full_motion_4d | Out-Null
    & $cli set $p cache_reuse off | Out-Null
    & $cli set $p coarse_blur off | Out-Null
    Start-Sleep -Milliseconds 450
    $fs_s = (& $cli status $p) | ConvertFrom-Json
    $fs_t = (& $cli trace $p 40) | ConvertFrom-Json

    & $cli set $p cache_reuse on | Out-Null
    & $cli set $p coarse_blur on | Out-Null
    & $cli set $p leading_edge on | Out-Null
    & $cli set $p tile_budget 18 | Out-Null
    Start-Sleep -Milliseconds 450
    $le_s = (& $cli status $p) | ConvertFrom-Json
    $le_t = (& $cli trace $p 40) | ConvertFrom-Json

    & $cli set $p leading_edge off | Out-Null
    & $cli set $p tile_budget 100 | Out-Null
    Start-Sleep -Milliseconds 400
    $df_s = (& $cli status $p) | ConvertFrom-Json
    $df_t = (& $cli trace $p 40) | ConvertFrom-Json

    & $cli set $p scenario slow_object | Out-Null
    & $cli set $p leading_edge on | Out-Null
    & $cli set $p tile_budget 18 | Out-Null
    Start-Sleep -Milliseconds 400
    $so_s = (& $cli status $p) | ConvertFrom-Json
    $so_t = (& $cli trace $p 40) | ConvertFrom-Json

    $row = [PSCustomObject]@{
      kind = $kind
      load_pct = $pct
      iters = $fs_s.load.iters
      full_gpu_us = [math]::Round($fs_t.mean_total_gpu_us, 1)
      lead4d_gpu_us = [math]::Round($le_t.mean_total_gpu_us, 1)
      diff_gpu_us = [math]::Round($df_t.mean_total_gpu_us, 1)
      slow_gpu_us = [math]::Round($so_t.mean_total_gpu_us, 1)
      lead4d_speedup = [math]::Round($fs_t.mean_total_gpu_us / [math]::Max($le_t.mean_total_gpu_us, 1), 2)
      diff_speedup = [math]::Round($fs_t.mean_total_gpu_us / [math]::Max($df_t.mean_total_gpu_us, 1), 2)
      slow_speedup = [math]::Round($fs_t.mean_total_gpu_us / [math]::Max($so_t.mean_total_gpu_us, 1), 2)
    }
    Write-Output ($row | ConvertTo-Json -Compress)
  }
}

Write-Output "=== DEADLINE_120HZ_OVERLOAD_CHECK (ray_bw 150%) ==="
& $cli set $p pacer deadline | Out-Null
& $cli set $p load_pct 150 | Out-Null
& $cli set $p scenario full_motion_4d | Out-Null
& $cli set $p cache_reuse off | Out-Null
& $cli set $p coarse_blur off | Out-Null
Start-Sleep -Milliseconds 800
$ov_f = (& $cli status $p) | ConvertFrom-Json
& $cli set $p cache_reuse on | Out-Null
& $cli set $p coarse_blur on | Out-Null
& $cli set $p leading_edge on | Out-Null
& $cli set $p tile_budget 18 | Out-Null
Start-Sleep -Milliseconds 800
$ov_l = (& $cli status $p) | ConvertFrom-Json
Write-Output ("FULLSCREEN_150%: fps={0:F1} interval_us={1} missed_total={2}" -f (1000000.0 / [math]::Max($ov_f.smoothed_present_interval_us, 1)), $ov_f.smoothed_present_interval_us, $ov_f.missed_deadlines)
Write-Output ("LEAD_4D_150%:    fps={0:F1} interval_us={1} missed_total={2}" -f (1000000.0 / [math]::Max($ov_l.smoothed_present_interval_us, 1)), $ov_l.smoothed_present_interval_us, $ov_l.missed_deadlines)

& $cli stop $p | Out-Null
