Get-Process | Sort-Object PagedMemorySize64 -Descending | Select-Object -First 12 Name, Id, @{n = 'CommitGB'; e = { [math]::Round($_.PagedMemorySize64 / 1GB, 2) } }, @{n = 'WorkingSetGB'; e = { [math]::Round($_.WorkingSet64 / 1GB, 2) } } | Format-Table -AutoSize | Out-String -Width 200
Get-CimInstance Win32_PageFileUsage | Select-Object Name, AllocatedBaseSize, CurrentUsage, PeakUsage | Format-Table -AutoSize | Out-String
$os = Get-CimInstance Win32_OperatingSystem
"Commit limit GB: {0:N1}  free GB: {1:N1}" -f ($os.TotalVirtualMemorySize / 1MB), ($os.FreeVirtualMemory / 1MB)
