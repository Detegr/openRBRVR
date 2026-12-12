# openRBRVR

[🇬🇧](README.md) - [🇨🇿](README_CZ.md) - [🇫🇷](README_FR.md)

![Logo openRBRVR](img/openRBRVR.png)

VR plugin s otevřeným zdrojovým kódem pro Richard Burns Rally.

## Návod na instalaci

Plugin lze nainstalovat pomocí oficiálního instalátoru [RSF](https://rallysimfans.hu).

## Nastavení

Nastavení pluginu můžete změnit v nabídce `Options -> Plugins -> openRBRVR`
a z téže nabídky ho uložit do souboru `Plugins/openRBRVR.toml`.

## Často kladené dotazy

- Viz [FAQ](https://github.com/Detegr/openRBRVR/blob/master/FAQ_CZ.md).

## Pokyny pro sestavení (pouze pro vývojáře)

Nainstalujte [Zig 0.16.0](https://ziglang.org/download/0.16.0/zig-x86_64-windows-0.16.0.zip)
a přidejte `glslangValidator` do proměnné `PATH` pro kompilaci shaderů DXVK.
Příkaz `zig build` sestaví plugin a jeho knihovnu `d3d9.dll` a uloží soubory
do adresáře `zig-out`.

Pro sestavení vydávané verze použijte `zig build --release=fast`. Pro instalaci
přímo do adresáře RBR použijte `zig build --release=fast --prefix "/path/to/RBR"`.

Přiložený `Makefile` usnadňuje spouštění těchto příkazů.

Příkazem `zig build cdb` vygenerujete soubor `compile_commands.json` pro
jazykové servery C++.

## Poděkování

- [Kegetys](https://www.kegetys.fi/) za RBRVR, který ukázal, že je to možné.
- [TheIronWolf](https://github.com/TheIronWolfModding) za přidání podpory VR
  pro D3D9 do DXVK.
- Towerbrah za nápad použít fork od TheIronWolfa k implementaci podpory VR
  a za pomoc při ladění problémů s RBRHUD a RBRRX.
- [mika-n](https://github.com/mika-n) za zveřejnění zdrojového kódu
  [NGPCarMenu](https://github.com/mika-n/NGPCarMenu) a za spolupráci na zajištění
  kompatibility pluginu s RSF a RBRControls.

## Licence

Plugin je licencován pod Mozilla Public License 2.0 (MPL-2.0). Zdrojový kód
všech odvozených děl musí být zveřejněn.
