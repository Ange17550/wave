<p align="center">
  <img src="assets/banner.jpg" alt="Wave" width="100%" />
</p>

# Wave (v0.5)

Application C++20 native Windows de **bureau distant et streaming de jeux à faible latence** sur réseau local (LAN / Wi-Fi), avec intégration directe aux **bureaux virtuels Windows (`Win + Tab`)**.

## Fonctionnalités

- **Streaming vidéo rapide (75+ FPS)** :
  - Capture DXGI Desktop Duplication avec repli automatique sur GDI `BitBlt` (fonctionne même écran éteint).
  - Moteur **JPEG Delta** (envoi uniquement des rectangles modifiés + mise à jour GPU partielle Direct2D) et option **H.264** (Media Foundation).
  - Sélecteur **Multi-GPU** côté hôte pour choisir quel GPU encode le stream.
- **Bureaux virtuels Windows (`Win + Tab`)** :
  - Ouvre automatiquement le PC distant sur un nouveau bureau virtuel dédié, permettant de basculer instantanément entre votre PC local et le PC distant avec `Win + Tab` ou `Win + Ctrl + Flèches`.
- **Audio & Microphone WASAPI haute qualité** :
  - Son système du PC hôte en PCM 16 bits stéréo sans compression (bouton `Son: ON/OFF` dans le HUD).
  - Microphone bidirectionnel Client → Hôte (`Mic: ON/OFF`).
- **Manette Xbox One (XInput)** :
  - Lecture XInput à 120 Hz + bouton Xbox Guide + retour de vibrations.
  - Émulation native de manette Xbox 360 côté hôte via **ViGEmClient** intégré (nécessite le pilote [ViGEmBus](https://github.com/nefarius/ViGEmBus/releases) sur le PC hôte), avec bascule automatique sur clavier/souris (`SendInput`) si ViGEmBus n'est pas installé.
- **Mode Jeu / FPS (`F8`)** :
  - Verrouille le curseur et transmet les déplacements bruts (`WM_INPUT` Raw Input) pour les jeux 3D/FPS.
- **Sécurité & Productivité** :
  - Chiffrement **AES-256-GCM** de bout en bout (CNG `bcrypt.lib`) dérivé du code PIN et de nonces aléatoires.
  - Détection automatique des PC sur le LAN (UDP broadcast).
  - Presse-papiers partagé bidirectionnel et transfert de fichiers par glisser-déposer (enregistrés sur `Bureau\Wave_Recus\`).
  - Réduction en zone de notification (`✕`) pour laisser le serveur actif en continu.

## Compilation (Windows / MSVC + CMake)

```powershell
cmake -S . -B build
cmake --build build --config Release
```

L'exécutable généré se trouve dans `build\Release\wave.exe`.

## Utilisation

1. **PC Hôte (fixe)** : lancez `wave.exe`, choisissez un code PIN et votre GPU d'encodage, puis cliquez sur **Partager ce PC**.
   *(Pour la manette Xbox dans les jeux natifs, installez ViGEmBus sur le PC hôte.)*
2. **PC Client (portable)** : lancez `wave.exe`, sélectionnez le PC détecté automatiquement (ou saisissez son IP), puis cliquez sur **Se connecter au PC distant**.
3. **Raccourcis utiles** :
   - `Win + Tab` : basculer entre votre bureau local et le PC distant
   - `F8` : activer/désactiver le mode souris Jeu (FPS)
   - `Ctrl + Alt + Q` : quitter la session distante
