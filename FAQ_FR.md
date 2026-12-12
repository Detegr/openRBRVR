# Questions fréquentes

[🇬🇧](FAQ.md) - [🇨🇿](FAQ_CZ.md) - [🇫🇷](FAQ_FR.md)

## Le plugin ne démarre pas

### d3d9.dll incompatible

Le fichier `d3d9.dll` dans le dossier de RBR doit provenir de la version
distribuée d’openRBRVR. Fermez RBR et réinstallez openRBRVR, ou décompressez
l’archive de la version dans le dossier de RBR pour remplacer `d3d9.dll`.
Dans le lanceur RSF, activez la réalité virtuelle et sélectionnez openRBRVR.

## Puis-je utiliser OpenXR à la place d’OpenVR ou de SteamVR ?

Oui. Richard Burns Rally est une application 32 bits. L’environnement
d’exécution OpenXR actif doit donc prendre en charge les applications 32 bits
et votre casque. SteamVR prend en charge OpenXR en 32 bits depuis la version
2.17. Pour en profiter, définissez SteamVR comme environnement d’exécution
OpenXR dans les paramètres de SteamVR.
Consultez les [notes de publication de SteamVR 2.17 de Valve](https://steamcommunity.com/games/250820/announcements/detail/679635225181946199).

## Puis-je voir mes mains dans le cockpit ?

En mode OpenXR, le plugin peut afficher vos mains si l’environnement
d’exécution prend en charge `XR_EXT_hand_tracking`. Activez
`Options -> Plugins -> openRBRVR -> OpenXR settings -> Use hand tracking`
et enregistrez les paramètres du plugin, ou utilisez la configuration suivante
dans `Plugins/openRBRVR.toml`.

```toml
runtime = 'openxr'

[OpenXR]
handTracking = true
```

### Quest 3 avec Virtual Desktop (VDXR)

- Activez **Hands and body tracking** dans les paramètres du casque.
- Dans l’application Virtual Desktop du casque, activez
  **Forward tracking data to PC** dans **Streaming** et **Hand Tracking**
  dans **Input**.

## Erreur OpenComposite « unsupported apptype »

Dans l’utilitaire de sélection de l’environnement d’exécution OpenComposite,
sélectionnez le mode `SteamVR` pour `RichardBurnsRally_SSE.exe`. Cela désactive
OpenComposite pour RBR et permet à openRBRVR d’utiliser sa propre implémentation
d’OpenXR.

## Comment recentrer la vue en VR ?

- Sélectionnez `Options -> Plugins -> openRBRVR -> Recenter VR view`.
- Pour assigner cette fonction à un bouton, utilisez RBRControls.

## Comment déplacer mon siège ?

- Assignez un ou plusieurs boutons au déplacement du siège dans RBRControls.

## Les textes des menus de RBR sont absents

- Augmentez la résolution 2D à 800×600 ou plus.

## Le jeu s’affiche toujours sur un « écran » dans l’environnement VR

- Les menus peuvent s’afficher sur un écran virtuel. Si la spéciale s’affiche
  elle aussi sur cet écran, vérifiez que l’environnement d’exécution VR
  est correctement installé.

## Certaines textures scintillent ou clignotent

- Cela peut arriver lorsque l’anticrénelage, le filtrage anisotrope ou les deux
  sont désactivés. Augmentez le niveau du filtrage anisotrope et essayez d’augmenter
  aussi l’anticrénelage si votre configuration le permet.

## Comment régler l’anticrénelage pour chaque spéciale ?

- Définissez `antiAliasing` dans une section `[gfx.<group>]` de
  `Plugins/openRBRVR.toml` et indiquez les identifiants des spéciales dans
  `stages`. Utilisez `antiAliasing = 0` pour le désactiver sur les spéciales
  exigeantes. Consultez [openRBRVR.toml.sample](openRBRVR.toml.sample).

## openRBRVR prend-il en charge le rendu fovéal ?

- Oui, en mode OpenXR avec un environnement d’exécution qui prend en charge
  les quatre vues ou qui est compatible avec la couche Quad-Views-Foveated
  fournie. Activez
  `Options -> Plugins -> openRBRVR -> OpenXR settings -> Use quad-view rendering`,
  enregistrez les paramètres et redémarrez le jeu.
- Pour vérifier que les quatre vues sont actives, activez `Debug information`
  et réglez `Debug info contents` sur `All` dans `Debug settings`.
  L’affichage de débogage indique les résolutions des vues périphériques
  et centrales lorsque les quatre vues sont actives.
- Pour les réglages avancés de la couche fournie, consultez la
  [documentation de Quad-Views-Foveated](https://github.com/mbucchia/Quad-Views-Foveated/wiki/Advanced-Configuration).

## Le plugin fonctionne-t-il sous Linux ?

- Le [guide de configuration sous Linux](linux.md) décrit une configuration
  qui a fonctionné avec openRBRVR 2.2.2.
