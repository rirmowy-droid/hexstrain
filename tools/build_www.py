"""Copies the HEX▲STRAIN page (index.html, the same file as the web version) into the app's assets.
Inside the app the page finds the HexNative bridge and lets the C++ engine make the sound."""
import pathlib, shutil
root = pathlib.Path(__file__).resolve().parent.parent
www = root / 'app' / 'src' / 'main' / 'assets' / 'www'
www.mkdir(parents=True, exist_ok=True)
shutil.copy(root / 'index.html', www / 'index.html')
print('copied index.html', (www / 'index.html').stat().st_size, 'bytes')
