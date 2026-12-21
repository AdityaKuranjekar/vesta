param([string]$Dir = "assets/readme")
$chrome = "C:\Program Files\Google\Chrome\Application\chrome.exe"
$tmp = Join-Path $env:TEMP "vesta-diagrams-profile"
foreach ($svg in Get-ChildItem (Join-Path $Dir "*.svg")) {
  $text = Get-Content -Raw $svg.FullName
  $m = [regex]::Match($text, 'width="(\d+)" height="(\d+)"')
  $w = $m.Groups[1].Value
  $h = $m.Groups[2].Value
  $png = [IO.Path]::ChangeExtension($svg.FullName, ".png")
  $url = "file:///" + ($svg.FullName -replace '\\', '/')
  $cargs = @("--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=2", "--window-size=$w,$h", "--user-data-dir=$tmp", "--screenshot=$png", $url)
  Start-Process $chrome -ArgumentList $cargs -Wait -NoNewWindow
}
