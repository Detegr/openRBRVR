# openRBRVR

[🇬🇧](README.md) - [🇨🇿](README_CZ.md) - [🇫🇷](README_FR.md)

![Logo d’openRBRVR](img/openRBRVR.png)

Plugin VR open source pour Richard Burns Rally.

## Instructions d’installation

Ce plugin peut être installé avec le programme d’installation officiel
de [RSF](https://rallysimfans.hu).

## Configuration

Vous pouvez modifier les paramètres du plugin dans
`Options -> Plugins -> openRBRVR` et les enregistrer dans
`Plugins/openRBRVR.toml` depuis ce même menu.

## Questions fréquentes

- Consultez la [FAQ](https://github.com/Detegr/openRBRVR/blob/master/FAQ_FR.md).

## Instructions de compilation (pour les développeurs uniquement)

Installez [Zig 0.16.0](https://ziglang.org/download/0.16.0/zig-x86_64-windows-0.16.0.zip)
et ajoutez `glslangValidator` à votre `PATH` pour compiler les shaders de DXVK.
Exécutez `zig build` pour compiler le plugin et sa bibliothèque `d3d9.dll`,
puis installer les fichiers dans `zig-out`.

Pour compiler une version de production, utilisez `zig build --release=fast`.
Pour l’installer directement dans le dossier de RBR, utilisez
`zig build --release=fast --prefix "/path/to/RBR"`.

Le `Makefile` fourni facilite l’exécution de ces commandes.

Exécutez `zig build cdb` pour générer le fichier `compile_commands.json`
destiné aux serveurs de langage C++.

## Remerciements

- [Kegetys](https://www.kegetys.fi/) pour RBRVR, qui a montré que c’était possible.
- [TheIronWolf](https://github.com/TheIronWolfModding) pour avoir ajouté
  la prise en charge de la VR pour D3D9 dans DXVK.
- Towerbrah pour l’idée d’utiliser le fork de TheIronWolf pour mettre en œuvre
  la prise en charge de la VR et pour son aide au débogage des problèmes liés
  à RBRHUD et RBRRX.
- [mika-n](https://github.com/mika-n) pour avoir publié le code source de
  [NGPCarMenu](https://github.com/mika-n/NGPCarMenu) et contribué à rendre
  le plugin compatible avec RSF et RBRControls.

## Licence

Le plugin est distribué sous licence Mozilla Public License 2.0 (MPL-2.0).
Le code source de toutes les œuvres dérivées doit être publié.
