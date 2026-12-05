# RobloxUpscaleHost

Roblox penceresini Windows Graphics Capture ile yakalar, GPU'da upscale + keskinleştirme yapar ve
tıklamaları geçiren, her zaman üstte duran bir overlay'de gösterir. Roblox'a hiçbir şey enjekte edilmez.

NOT: Bu gerçek DLSS değildir (DLSS oyun motorundan derinlik/hareket vektörü ister). Mod'lar:
Bilinear, Catmull-Rom, Lanczos2 + RCAS tarzı keskinleştirme.

## Derleme (GitHub)
1. Bu klasörü yeni bir GitHub reposuna yükle.
2. Actions sekmesi -> "build" çalışır -> Artifacts -> RobloxUpscaleHost.exe indir.

## Kullanım
1. Roblox'u PENCERE modunda aç (F11 tam ekran kapalı), sonra RobloxUpscaleHost.exe'yi çalıştır.
2. Kısayollar: Ctrl+F1 mod, Ctrl+F2 / Ctrl+F3 keskinlik, Ctrl+F5 overlay aç/kapat, Ctrl+F4 çıkış.
3. RobloxUpscaleHost.ini:
   - Mode (0-2), Sharpness (0-100)
   - RenderScale: 100 = 1:1 (sadece keskinleştirme). 50-99 = Roblox penceresi ekranın o kadarına
     küçülür, overlay ekrana büyütür (gerçek upscale, FPS kazancı). Fare hareketi otomatik yeniden
     eşlenir (deneysel; fare imleci gerçek konumunda küçük bölgede görünür, oyun içi imleç doğru yerde).
4. ReShade: ReShade'i bu exe'ye (DirectX 10/11/12) kur, efektler overlay üzerine biner.
