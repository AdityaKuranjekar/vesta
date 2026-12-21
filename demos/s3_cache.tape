# s3_cache: S3 tool-wait cache retention quick grid cell + chafa fallback (T254)
Output assets/s3_cache.gif

Set Shell "bash"
Set Width 1200
Set Height 650
Set FontSize 18
Set Theme "Catppuccin Mocha"
Set Padding 16
Set Framerate 24
Set TypingSpeed 40ms

Sleep 1s
Type "bash scripts/demo/toolwait.sh --sessions 100 --duration 10 --budget 25 --cold 50"
Enter
Sleep 10s
Type "if command -v chafa >/dev/null 2>&1 && [ -f assets/headline_s3.png ]; then chafa --size=90x24 assets/headline_s3.png; else echo '[chafa fallback] headline chart: assets/headline_s3.png'; fi"
Enter
Sleep 5s
Sleep 2s
