param(
    [ValidateSet('p4','c6')][string]$Chip,
    [ValidateSet('packet','stream','tick')][string]$Mode,
    [string]$ExperimentPath = 'work/offload-bench/optimize',
    [string]$ImageLabel = $Mode
)
$ErrorActionPreference = 'Stop'
$experiment = (Resolve-Path $ExperimentPath).Path
$bench = (Resolve-Path "$experiment/..").Path
$work = (Resolve-Path "$bench/..").Path
$env:IDF_TOOLS_PATH = "$work/idf-tools"
$env:IDF_PATH = "$work/idf554"
$env:ESP_IDF_VERSION = '5.5'
$env:IDF_COMPONENT_CACHE_PATH = "$work/component-cache"
$env:Path = "$work/idf-tools/tools/riscv32-esp-elf/esp-14.2.0_20260121/riscv32-esp-elf/bin;$work/idf-tools/tools/cmake/3.30.2/bin;$work/idf-tools/tools/ninja/1.12.1;$env:Path"
$py = (Resolve-Path "$work/idf-tools/python_env/*/Scripts/python.exe").Path
$build = "$bench/bulk-$Chip-build"
$sdk = "$experiment/$Chip-$Mode.sdkconfig"
$job = if ($Chip -eq 'p4') {
    @("$bench/p4-bulk", 'offload_sink.elf')
} else {
    @("$work/hosted-2.13.1/slave", 'network_adapter.elf')
}
$log = "$experiment/bulk-$Chip-$Mode-build.log"
& $py "$env:IDF_PATH/tools/idf.py" -C $job[0] -B $build -D "SDKCONFIG=$sdk" -D "SDKCONFIG_DEFAULTS=" -D "IDF_TARGET=esp32$Chip" build *> $log
if ($LASTEXITCODE -ne 0) {
    Get-Content $log -Tail 30
    exit 1
}
Push-Location $build
try {
    $destination = "$experiment/bulk-$ImageLabel-$Chip"
    & "$env:USERPROFILE/.platformio/penv/Scripts/python.exe" -m esptool --chip "esp32$Chip" merge-bin -o "$destination.bin" '@flash_args'
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Copy-Item $job[1] "$destination.elf"
} finally { Pop-Location }
