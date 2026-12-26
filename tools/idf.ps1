# Runs idf.py on firmware/ with the ESP-IDF 5.5.4 checkout in work/. Without it, uses the activated ESP-IDF.
#   tools/idf.ps1                         build
#   tools/idf.ps1 --port COM5 flash monitor
#   tools/idf.ps1 -SignageBench build     play each signage page for a few seconds and log its speed
#   tools/idf.ps1 -Emulator build         the same for esp-emu, which lacks two instructions of the blur
param(
    [switch]$SignageBench,
    [switch]$Emulator,
    [Parameter(ValueFromRemainingArguments)][string[]]$IdfArgs = @('build')
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$work = "$root/work"
if (Test-Path "$work/idf554") {
    $env:IDF_PATH = "$work/idf554"
    $env:IDF_TOOLS_PATH = "$work/idf-tools"
    $env:ESP_IDF_VERSION = '5.5'
    $env:IDF_PYTHON_ENV_PATH = (Resolve-Path "$work/idf-tools/python_env/*").Path
    $tools = "$work/idf-tools/tools"
    $env:Path = "$tools/riscv32-esp-elf/esp-14.2.0_20260121/riscv32-esp-elf/bin;$tools/cmake/3.30.2/bin;$tools/ninja/1.12.1;$env:Path"
}
$python = "$env:IDF_PYTHON_ENV_PATH/Scripts/python.exe"
$build = if ($Emulator) { "$root/firmware/build-emulator" } elseif ($SignageBench) { "$root/firmware/build-signage-bench" } else { "$root/firmware/build" }
$options = @('-C', "$root/firmware", '-B', $build, '-D', "SDKCONFIG=$build/sdkconfig")
if ($SignageBench -or $Emulator) { $options += @('-D', 'SIGNAGE_BENCH=1', '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.bench') }
if ($Emulator) { $options += @('-D', 'SIGNAGE_EMULATOR=1') }
& $python "$env:IDF_PATH/tools/idf.py" @options @IdfArgs
exit $LASTEXITCODE
