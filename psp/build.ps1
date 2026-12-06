param(
  [string]$PspDev = $env:PSPDEV,
  [string]$PspDeps = $env:PSP_DEPS,
  [string]$SdlSource
)
$ErrorActionPreference = 'Stop'
if (!$PspDev) { throw 'Set PSPDEV or pass -PspDev to the Windows PSP toolchain root.' }
if (!$PspDeps) { $PspDeps = Join-Path $PspDev 'psp' }
$sdk = (Resolve-Path -LiteralPath $PspDev).Path.Replace('\','/')
$deps = (Resolve-Path -LiteralPath $PspDeps).Path.Replace('\','/')
if ($SdlSource) { $SdlSource = (Resolve-Path -LiteralPath $SdlSource).Path }
$env:PSPDEV = $sdk
$env:PATH = "$sdk/bin;$env:PATH"
Set-Location $PSScriptRoot
$lib="$sdk/psp/sdk/lib"
$include=@("-I$sdk/psp/sdk/include","-I$sdk/psp/include","-I$sdk/psp/include/SDL2","-I$deps/include",'-Ideps')
$objects=@()
if ($env:STEAM_PSP_OSK_FIXTURE -eq "1") { $oskFixture = @("-DSTEAM_PANEL_OSK_TEST=1") } else { $oskFixture = @() }
$fixture=@()

if ($env:STEAM_PSP_FIXTURE -eq "1") { $fixture+= "-DSTEAM_PANEL_UI_TEST=1" }
if ($env:STEAM_PSP_DEV -eq "1") { $fixture+= "-DSTEAM_PANEL_DEV=1" }
foreach ($item in 'main','network','steam','view','bitmap_font','keyboard','entropy','clock','panel_power','downloads','backgrounds','background_player','locale','debug_info','diagnostic_log','notice_audio','status_notice','update','profile','favorites','screenshot','image_store','memory_profile','deps/cJSON') {
  $object=($item -replace '.*/','')+'.o'
  & psp-gcc -Os -ffunction-sections -fdata-sections -g0 -G0 -Wall -Wextra -std=gnu11 -D_PSP_FW_VERSION=660 @include @fixture @oskFixture -c "$item.c" -o $object
  if ($LASTEXITCODE) { exit $LASTEXITCODE }
  $objects+=$object
}
# Link the smaller PSP renderer ahead of the SDK SDL archive. It uses the SDK
# configuration and the matching SDL 2.32.10 internal headers.
if (!$SdlSource) {
    $sdlVersion = '2.32.10'
    $sdlDirectory = "SDL2-$sdlVersion"
    $cache = (New-Item -ItemType Directory -Path '.deps' -Force).FullName
    $SdlSource = Join-Path $cache $sdlDirectory
    if (!(Test-Path -LiteralPath (Join-Path $SdlSource 'src/render/psp/SDL_render_psp.c'))) {
        $archivePath = Join-Path $cache "$sdlDirectory.tar.gz"
        $expectedHash = '5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165'
        if (!(Test-Path -LiteralPath $archivePath) -or
            (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash -ne $expectedHash) {
            $sdlUrl = "https://github.com/libsdl-org/SDL/releases/download/release-$sdlVersion/$sdlDirectory.tar.gz"
            Invoke-WebRequest -UseBasicParsing -Uri $sdlUrl -OutFile $archivePath
        }
        if ((Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash -ne $expectedHash) {
            throw 'The downloaded SDL2 source archive did not match its SHA-256 digest.'
        }
        & tar.exe -xf $archivePath -C $cache "$sdlDirectory/src" "$sdlDirectory/LICENSE.txt"
        if ($LASTEXITCODE) { throw 'Could not extract SDL2 source files.' }
    }
}
$sdlSource = (Resolve-Path -LiteralPath $SdlSource).Path.Replace('\','/')
& psp-gcc -O2 -ffunction-sections -fdata-sections -G0 -DNDEBUG -D_PSP_FW_VERSION=660 -DUSING_GENERATED_CONFIG_H @include "-I$sdlSource/src/render/psp" -c deps/steam_panel_sdl_psp.c -o steam_panel_sdl_psp.o
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$objects += 'steam_panel_sdl_psp.o'
& psp-gcc -G0 @include -c ark_random.S -o ark_random.o
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$objects += "ark_random.o"
& psp-gcc -G0 @include -c notice_sound.S -o notice_sound.o
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$objects += "notice_sound.o"
$libraries=@('-lSDL2_image','-lSDL2','-ljpeg','-lpng','-lGL','-lpspvram','-lcurl','-lmbedtls','-lmbedx509','-lmbedcrypto','-lz','-lpspdebug','-lpsputility','-lpspnet','-lpspnet_inet','-lpspnet_apctl','-lpspnet_resolver','-lpspwlan','-lpspaudio','-lpspvfpu','-lpspdisplay','-lpspgu','-lpspge','-lpsphprm','-lpspctrl','-lpsppower','-lpsprtc','-lpspreg','-lpthreadglue','-lpthread','-lm','-lcglue','-lc','-lpspsdk','-lpspmodinfo','-lpspuser','-lgcc')
& psp-gcc "-specs=$lib/prxspecs" "-Wl,-q,-T$lib/linkfile.prx,-zmax-page-size=128,-Map=SteamPanel.map,--gc-sections,--wrap=time,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=memalign,--wrap=free" "-L$lib" "-L$sdk/psp/lib" "-L$deps/lib" @objects '-Wl,--start-group' @libraries '-Wl,--end-group' -o SteamPanel.elf
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$orderedDir = (New-Item -ItemType Directory -Force ordered-imports).FullName
$stubObjects = [regex]::Matches((Get-Content SteamPanel.map -Raw),
  '(?m)^ \.sceStub\.text\s+0x[0-9a-f]+\s+0x[0-9a-f]+\s+(?<archive>[^\r\n]+?\.a)\((?<member>[^)]+)\)')
$stubPaths=@()
Push-Location $orderedDir
try {
    foreach ($entry in $stubObjects | Sort-Object { $_.Groups['member'].Value }) {
        $member=$entry.Groups['member'].Value
        $archive=$entry.Groups['archive'].Value
        & psp-ar x $archive $member
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
        $stubPaths+=Join-Path $orderedDir $member
    }
} finally { Pop-Location }
if ($stubPaths.Count -eq 0 -or ($stubPaths | Sort-Object -Unique).Count -ne $stubPaths.Count) { throw 'Import object map is incomplete or ambiguous.' }
$linkArgs=@("-specs=$lib/prxspecs","-Wl,-q,-T$lib/linkfile.prx,-zmax-page-size=128,-Map=SteamPanel.map,--gc-sections,--wrap=time,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=memalign,--wrap=free","-L$lib","-L$sdk/psp/lib","-L$deps/lib")
@($linkArgs + $objects + ($stubPaths | ForEach-Object { '"' + $_ + '"' }) + '-Wl,--start-group' + $libraries + '-Wl,--end-group' + '-o' + 'SteamPanel.elf') | Set-Content link.rsp -Encoding ascii
& psp-gcc '@link.rsp'
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$fixup=& psp-fixup-imports SteamPanel.elf 2>&1
$fixup
if ($fixup -match 'Warning: could not fixup') { throw 'Import ordering check failed.' }
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& psp-prxgen SteamPanel.elf SteamPanel.prx
if ($LASTEXITCODE) { exit $LASTEXITCODE }

& psp-gcc -O2 -G0 -Wall -Wextra -D_PSP_FW_VERSION=660 @include -c panel_power_kernel.c -o panel_power_kernel.o
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& psp-gcc -G0 @include -c panel_power_imports.S -o panel_power_imports.o
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& psp-gcc -nostdlib -nostartfiles "-L$lib" "-Wl,-q,-T$lib/linkfile.prx,-zmax-page-size=128" panel_power_kernel.o panel_power_imports.o -lpspdisplay_driver -lpspctrl_driver -lpsppower_driver -lpspmodinfo -lpspsdk -lpspkernel -lgcc -o SteamPanelPower.elf
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$powerFixup=& psp-fixup-imports SteamPanelPower.elf 2>&1
$powerFixup
if ($LASTEXITCODE -or $powerFixup -match 'Warning: could not fixup') { throw 'Power module import ordering check failed.' }
& psp-prxgen SteamPanelPower.elf SteamPanelPower.prx

if ($LASTEXITCODE) { exit $LASTEXITCODE }
$dest = Join-Path $PSScriptRoot '../dist/PSP/GAME/SteamPanel'
New-Item -ItemType Directory -Force $dest | Out-Null
$picture = if (Test-Path -LiteralPath 'PIC1.png') { 'PIC1.png' } else { 'NULL' }
& pack-pbp (Join-Path $dest 'EBOOT.PBP') PARAM.SFO ICON0.png NULL NULL $picture NULL SteamPanel.prx NULL
if ($LASTEXITCODE) { exit $LASTEXITCODE }
foreach ($asset in 'runtime/BitmapFonts','runtime/cacert.pem','runtime/github-ca.pem','runtime/profile-ca.pem',
                   'runtime/steam.example.ini','SteamPanelPower.prx') {
    Copy-Item -LiteralPath $asset -Destination $dest -Recurse -Force
}
