@echo off
setlocal
rem Five little-endian DWORDs: stage, capset count, wire, caps, last response.
for /f "delims=" %%K in ('reg query HKLM\SYSTEM\CurrentControlSet\Enum\PCI ^| findstr /i "VEN_1AF4.DEV_1050"') do (
  reg query "%%K" /s | findstr /i "XpNptResult xpnpt"
)
sc query xpnpt
