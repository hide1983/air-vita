# Installer AirVita (application Mac)

Un assistant qui fait **tout** à la place de l'utilisateur :

- trouve la PS Vita sur le Wi-Fi (serveur FTP de VitaShell) ;
- envoie et **installe AirVita** sur la Vita (sans toucher à VitaShell, grâce à sa commande FTP « PROM ») ;
- copie le **plugin manette** et l'ajoute à la configuration de taiHEN (avec une copie de sauvegarde `config_avant_airvita.txt`) ;
- envoie les **réglages** d'AirVita (nom de l'écran, son, manette Bluetooth ou Wi-Fi, recopie automatique) ;
- installe et démarre l'**agent du Mac**, et ouvre le bon panneau de Réglages Système pour l'autoriser.

L'utilisateur n'a besoin ni de VitaSDK, ni du Terminal, ni d'un client FTP : tout est compris dans l'application.

## Fabriquer l'application (toi, une fois par version)

Il faut VitaSDK et les outils de développement d'Apple (`xcode-select --install`), comme pour compiler AirVita.

```sh
cd ~/airplayvita/AirVita/installer
bash make_release.sh
```

Le script compile le plugin, AirVita, l'agent (Intel + Apple Silicon) et l'assistant, puis produit :

- `dist/Installer AirVita.app`
- `dist/Installer-AirVita-<version>.zip` ← le fichier à partager

Options : `DS4=OFF bash make_release.sh` pour un plugin « Pro Controller » au lieu de « manette PS4 », `KERNEL_INPUT=OFF` pour désactiver la manette hors d'AirVita.

## Utilisation (n'importe qui)

1. Décompresser le .zip, glisser **Installer AirVita** dans Applications, l'ouvrir.
2. Suivre les étapes : Vita (VitaShell, bouton SELECT, puis « Installer sur la Vita »), Mac (« Installer l'agent », puis l'autoriser), Réglages.
3. Redémarrer la Vita et lancer AirVita.

### Premier lancement : avertissement de macOS

L'application n'est pas signée par un développeur enregistré chez Apple, donc macOS bloque la première ouverture d'une application téléchargée :

- **macOS 15 et plus** : ouvrir l'application une fois (message d'avertissement), puis Réglages Système > Confidentialité et sécurité > en bas, **Ouvrir quand même**.
- **macOS 13–14** : clic droit (ou ctrl-clic) sur l'application > **Ouvrir** > Ouvrir.

Pour supprimer cet avertissement, il faudrait signer et faire « notariser » l'application avec un compte Apple Developer (99 $ par an).
