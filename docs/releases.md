# Release checklist (verificación de paquetes)

Objetivo: que cualquiera pueda verificar un paquete descargado antes de ejecutarlo.

1. **Build y empaquetado** (por plataforma):
   - Windows: `tools\package.ps1` → `dist\SonicHeroes-PC.zip`
   - Linux tar.gz: `tools/package-linux.sh` → `dist-linux\SonicHeroes-Linux.tar.gz`
   - Linux AppImage: `tools/package-appimage.sh` → `dist-linux\SonicHeroes-x86_64.AppImage`
2. **Checksums en TODOS los releases:** los scripts generan `SHA256SUMS.txt` junto a los paquetes.
   Súbelo como **asset del release** (`SHA256SUMS.txt`) y pega los hashes en el cuerpo del release
   (v0.9.5 lo hacía; v0.9.6 no: no omitirlos nunca).
   - Recomendado: firmar el archivo de checksums, p. ej. `cosign sign-blob --output-signature SHA256SUMS.txt.sig SHA256SUMS.txt`
     y subir la firma como asset. La firma permite verificar aunque el cuerpo del release cambie.
   - Verificación del usuario: `sha256sum -c SHA256SUMS.txt` (Linux) o `Get-FileHash` (Windows),
     y opcionalmente `cosign verify-blob --signature SHA256SUMS.txt.sig SHA256SUMS.txt`.
3. **El updater del juego ya verifica solo:** solo descarga de hosts de GitHub por https
   (`github.com`, `api.github.com`, `objects.githubusercontent.com`, `release-assets.githubusercontent.com`) y exige
   el digest `sha256:` del asset que devuelve la API de GitHub; si falta o no coincide, rechaza
   la actualización (`runtime/src/updater.cpp`, `ApplyUpdate`).
4. Publicar el release con los assets: `SonicHeroes-PC.zip`, `SonicHeroes-Linux.tar.gz`,
   `SonicHeroes-x86_64.AppImage`, `SHA256SUMS.txt` (+ `.sig` si se firma).
5. **Nunca incluir datos del juego** en los paquetes ("the game is not included"): solo el runtime
   y el arte propio (`.pak`, fuentes con licencia OFL, `LEEME.txt`).
