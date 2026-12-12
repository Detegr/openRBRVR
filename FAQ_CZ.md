# Často kladené dotazy

[🇬🇧](FAQ.md) - [🇨🇿](FAQ_CZ.md) - [🇫🇷](FAQ_FR.md)

## Plugin se nespustí

### Nekompatibilní d3d9.dll

Soubor `d3d9.dll` v adresáři RBR musí pocházet z distribučního archivu openRBRVR.
Ukončete RBR a přeinstalujte openRBRVR nebo rozbalte archiv do adresáře RBR
a nahraďte soubor `d3d9.dll`. V RSF Launcheru zapněte virtuální realitu
a vyberte openRBRVR.

## Můžu použít OpenXR místo OpenVR/SteamVR?

Ano. Richard Burns Rally je 32bitová aplikace, takže aktivní běhové prostředí
OpenXR musí podporovat 32bitové aplikace i vaše VR brýle. SteamVR přidalo
podporu 32bitového OpenXR ve verzi 2.17. Pokud ji chcete využít, v nastavení
SteamVR zvolte SteamVR jako běhové prostředí OpenXR.
Viz [poznámky společnosti Valve k vydání SteamVR 2.17](https://steamcommunity.com/games/250820/announcements/detail/679635225181946199).

## Můžu v kokpitu vidět své ruce?

Zobrazení sledovaných rukou je k dispozici v režimu OpenXR, pokud běhové
prostředí podporuje `XR_EXT_hand_tracking`. Zapněte
`Options -> Plugins -> openRBRVR -> OpenXR settings -> Use hand tracking`
a uložte nastavení pluginu, nebo použijte následující nastavení v souboru
`Plugins/openRBRVR.toml`.

```toml
runtime = 'openxr'

[OpenXR]
handTracking = true
```

### Quest 3 s Virtual Desktopem (VDXR)

- V nastavení VR brýlí zapněte **Hands and body tracking**.
- V aplikaci Virtual Desktop ve VR brýlích zapněte **Forward tracking data to PC**
  v části **Streaming** a **Hand Tracking** v části **Input**.

## Chyba OpenComposite „unsupported apptype“

V přepínači běhového prostředí OpenComposite nastavte pro
`RichardBurnsRally_SSE.exe` režim `SteamVR`. Tím vypnete OpenComposite pro RBR
a openRBRVR bude moci použít vlastní implementaci OpenXR.

## Jak znovu vycentruju obraz ve VR?

- Vyberte `Options -> Plugins -> openRBRVR -> Recenter VR view`.
- Pokud chcete tuto funkci přiřadit k tlačítku, použijte RBRControls.

## Jak si můžu posunout sedačku?

- Přiřaďte tlačítka pro posun sedačky v RBRControls.

## V nabídkách RBR chybí text

- Zvyšte 2D rozlišení na 800×600 nebo vyšší.

## Hra se ve VR pořád zobrazuje na „obrazovce“

- Nabídky se mohou zobrazovat na virtuální obrazovce. Pokud se na ní zobrazuje
  i rychlostní zkouška, zkontrolujte správnou instalaci běhového prostředí VR.

## Některé textury se chvějí nebo problikávají

- Může k tomu docházet při vypnutém vyhlazování hran, anizotropním filtrování
  nebo při vypnutí obou funkcí. Zvyšte úroveň anizotropního filtrování, a pokud
  to výkon počítače dovolí, zkuste zvýšit i úroveň vyhlazování hran.

## Jak nastavím vyhlazování hran pro jednotlivé rychlostní zkoušky?

- V souboru `Plugins/openRBRVR.toml` nastavte `antiAliasing` v sekci
  `[gfx.<group>]` a v položce `stages` uveďte ID rychlostních zkoušek. Pro
  náročné zkoušky můžete vyhlazování vypnout nastavením `antiAliasing = 0`.
  Viz [openRBRVR.toml.sample](openRBRVR.toml.sample).

## Podporuje openRBRVR foveované vykreslování?

- Ano, v režimu OpenXR s běhovým prostředím, které podporuje čtyři pohledy
  nebo funguje s přibalenou vrstvou Quad-Views-Foveated. Zapněte
  `Options -> Plugins -> openRBRVR -> OpenXR settings -> Use quad-view rendering`,
  uložte nastavení a restartujte hru.
- Chcete-li ověřit, že jsou čtyři pohledy aktivní, zapněte `Debug information`
  a v nabídce `Debug settings` nastavte `Debug info contents` na `All`.
  Když jsou čtyři pohledy aktivní, překryvná vrstva zobrazuje rozlišení
  periferních i centrálních pohledů.
- Podrobnosti o pokročilém nastavení přibalené vrstvy najdete v
  [dokumentaci Quad-Views-Foveated](https://github.com/mbucchia/Quad-Views-Foveated/wiki/Advanced-Configuration).

## Funguje plugin na Linuxu?

- [Návod pro Linux](linux.md) popisuje konfiguraci, která fungovala
  s openRBRVR 2.2.2.
