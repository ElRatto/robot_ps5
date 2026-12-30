"""Infohefte (PDF) fuer den Heftleser in der Raumuebersicht vorbereiten.

    py -I tools/hefte.py <ordner mit den PDFs> [ausgabe] [--nur-index]
    py -I tools/hefte.py --laden [ordner fuer die PDFs] [ausgabe]

--laden holt fehlende PDFs zuerst von der offiziellen Seite
(https://www.game-of-robot.de/infohefte.htm), Standard build/hefte_pdf.

Erwartet Infoheft_Robot1.pdf .. Infoheft_Robot4.pdf (eigene PDFs, die Hefte
sind urheberrechtlich geschuetzt und liegen dem Projekt nicht bei; auch die
Ausgabe nicht weitergeben). Ergebnis, Standard build/hefte:

    robotN/001.png ...   Seiten, 1920 Pixel breit, 256 Farben
    robotN/index.txt     "seiten N", "inhalt S", "versatz V" (PDF-Seite =
                         gedruckte Seite + V), dann je Raum
                         "raum R S K Y": PDF-Seite, Spalte (0 links,
                         1 rechts, 2 ganze Breite), Hoehe der Ueberschrift
                         in Promille

Der Ordner kommt als "hefte" in den Datenordner (PS5: neben eboot.elf).
Nur Windows: die Seiten zeichnet Windows selbst (Windows.Data.Pdf), den Text
liest pdftotext (liegt Git fuer Windows bei, sonst ueber PATH).
"""
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SEITE = "https://www.game-of-robot.de/infohefte.htm"
PDF_URL = "https://www.tom-games.de/games/"      # dorthin verlinkt SEITE
BREITE = 1920
PT_B, PT_H = 420, 595           # Seitengroesse A5 in Punkt
BAND = 35                       # Hoehe der Textstreifen in Punkt

PS = r"""
param([string]$Pdf, [string]$Ziel, [int]$Breite, [int]$Teil, [int]$Teile)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Runtime.WindowsRuntime, PresentationCore, WindowsBase
[void][Windows.Data.Pdf.PdfDocument, Windows.Data.Pdf, ContentType=WindowsRuntime]
[void][Windows.Storage.StorageFile, Windows.Storage, ContentType=WindowsRuntime]
$m = [System.WindowsRuntimeSystemExtensions].GetMethods() | ? { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 }
$op = $m | ? { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' } | select -First 1
$ac = $m | ? { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' } | select -First 1
function Wait-Op($o, $t) { $k = $op.MakeGenericMethod($t).Invoke($null, @($o)); $k.Wait(); $k.Result }
$f = Wait-Op ([Windows.Storage.StorageFile]::GetFileFromPathAsync($Pdf)) ([Windows.Storage.StorageFile])
$d = Wait-Op ([Windows.Data.Pdf.PdfDocument]::LoadFromFileAsync($f)) ([Windows.Data.Pdf.PdfDocument])
for ($i = $Teil; $i -lt $d.PageCount; $i += $Teile) {
    $p = $d.GetPage($i)
    $o = New-Object Windows.Data.Pdf.PdfPageRenderOptions
    $o.DestinationWidth = $Breite
    $ms = New-Object System.IO.MemoryStream
    $r = [System.IO.WindowsRuntimeStreamExtensions]::AsRandomAccessStream($ms)
    $ac.Invoke($null, @($p.RenderToStreamAsync($r, $o))).Wait()
    $ms.Position = 0
    $b = New-Object Windows.Media.Imaging.BitmapImage
    $b.BeginInit(); $b.CacheOption = 'OnLoad'; $b.StreamSource = $ms; $b.EndInit()
    $pal = New-Object Windows.Media.Imaging.BitmapPalette($b, 256)
    $c = New-Object Windows.Media.Imaging.FormatConvertedBitmap($b, [Windows.Media.PixelFormats]::Indexed8, $pal, 0)
    $e = New-Object Windows.Media.Imaging.PngBitmapEncoder
    $e.Interlace = 'Off'
    $e.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($c))
    $s = [IO.File]::Create((Join-Path $Ziel ('{0:000}.png' -f ($i + 1))))
    $e.Save($s); $s.Close(); $p.Dispose()
}
"""


def pdftotext() -> str:
    p = shutil.which("pdftotext")
    if p:
        return p
    git = shutil.which("git")
    for d in Path(git).resolve().parents if git else ():
        q = d / "mingw64" / "bin" / "pdftotext.exe"
        if q.exists():
            return str(q)
    sys.exit("pdftotext fehlt (liegt Git fuer Windows bei)")


def text(prog, pdf, *opt):
    r = subprocess.run([prog, "-enc", "UTF-8", *map(str, opt), str(pdf), "-"], capture_output=True, check=True)
    return r.stdout.decode("utf-8", "replace").split("\f")


def streifen(prog, pdf, spalten):
    """Zeilen mit Ort: (Seite, Spalte, Promille, Text); Spalte 2 = ganze Breite"""
    def lies(auftrag):
        sp, l, r, y = auftrag
        return sp, y, text(prog, pdf, "-layout", "-marginl", l, "-marginr", r,
                           "-margint", y, "-marginb", max(0, PT_H - y - BAND))

    # halb ueberlappend, damit keine Ueberschrift auf einer Grenze zerfaellt
    auftraege = [(sp, l, r, y) for sp, (l, r) in enumerate(((0, PT_B // 2), (PT_B // 2, 0), (0, 0))) if sp in spalten
                 for y in range(0, PT_H, BAND // 2)]
    out = []
    with ThreadPoolExecutor(4) as pool:
        for sp, y, seiten in pool.map(lies, auftraege):
            for s, t in enumerate(seiten):
                for z in t.splitlines():
                    z = z.strip()
                    if sp < 2:          # einzelne Zeichen der Nachbarspalte
                        z = re.sub(r"^\S{1,2}\s{2,}|\s{2,}\S{1,2}$", "", z)
                    if z:
                        out.append((s + 1, sp, y * 1000 // PT_H, z))
    return sorted(out, key=lambda a: (a[0], a[1], a[2]))


def glatt(s):
    return re.sub(r"[^a-z0-9]", "", s.lower().replace("ß", "ss"))


def raeume(heft, prog, pdf, seiten, versatz):
    """{Raum: (Seite, Spalte, Promille)}"""
    out = {}
    if heft == 3:               # keine Raumnummern im Heft
        return out
    z = streifen(prog, pdf, (2,) if heft == 2 else (0, 1))
    if heft == 1:
        for s, sp, y, t in z:
            m = re.fullmatch(r"Raum (\d+)", t)
            if m and sp < 2:
                out.setdefault(int(m[1]), (s, sp, y))
    elif heft == 2:             # Ueberschrift: ganze Zeile, Verweise enden anders
        for s, sp, y, t in z:
            m = re.fullmatch(r"Szene (\d+)(?: *[„,\"].*[“”\"]| *[„,\"].*[“”\"] *\(\w+\)| *\([^()]*\))?", t)
            if m and sp == 2:
                out.setdefault(int(m[1]), (s, sp, y))
    else:                       # "43, An der Nordmauer . . . S.34"
        for t in seiten:
            for m in re.finditer(r"(\d+), ([^\n]+?)[ .]*S\.(\d+)", t):
                r, name, s = int(m[1]), glatt(m[2]), int(m[3]) + versatz
                ort = (s, 2, 0)
                for s2, sp, y, u in z:
                    if s2 == s and sp < 2 and glatt(u) and name.startswith(glatt(u)) and len(glatt(u)) * 3 >= len(name) * 2:
                        ort = (s, sp, y)
                        break
                out.setdefault(r, ort)
    return out


def laden(ordner):
    """Fehlende PDFs von der offiziellen Quelle holen; vorhandene bleiben."""
    ordner.mkdir(parents=True, exist_ok=True)
    for heft in range(1, 5):
        pdf = ordner / f"Infoheft_Robot{heft}.pdf"
        if pdf.exists():
            print(f"{pdf.name} ist schon da")
            continue
        try:
            with urllib.request.urlopen(PDF_URL + pdf.name, timeout=30) as r:
                daten, soll = r.read(), r.headers.get("Content-Length")
        except OSError as e:
            sys.exit(f"{pdf.name}: Laden fehlgeschlagen ({e}).\nVon Hand laden: {SEITE}")
        if not daten.startswith(b"%PDF") or (soll and len(daten) != int(soll)):
            sys.exit(f"{pdf.name}: keine vollstaendige PDF-Datei erhalten.\nVon Hand laden: {SEITE}")
        pdf.write_bytes(daten)
        print(f"{pdf.name} geladen ({len(daten) / 1e6:.1f} MB)")


def main():
    arg = [a for a in sys.argv[1:] if a not in ("--nur-index", "--laden")]
    if "--laden" in sys.argv:
        arg = arg or [str(ROOT / "build" / "hefte_pdf")]
        laden(Path(arg[0]))
    if not arg:
        sys.exit(__doc__)
    quelle = Path(arg[0])
    ziel = Path(arg[1]) if len(arg) > 1 else ROOT / "build" / "hefte"
    prog = pdftotext()
    with tempfile.TemporaryDirectory() as tmp:
        skript = Path(tmp) / "seiten.ps1"
        skript.write_text(PS, encoding="utf-8")
        for heft in range(1, 5):
            pdf = quelle / f"Infoheft_Robot{heft}.pdf"
            if not pdf.exists():
                print(f"{pdf.name} fehlt, ausgelassen")
                continue
            d = ziel / f"robot{heft}"
            d.mkdir(parents=True, exist_ok=True)
            seiten = text(prog, pdf, "-layout")
            if not seiten[-1].strip():
                seiten.pop()
            inhalt = next((i + 1 for i, t in enumerate(seiten) if "inhaltsverzeichnis" in t.lower()), 1)
            versatz = inhalt - 1        # das Inhaltsverzeichnis ist Seite 1
            r = raeume(heft, prog, pdf, seiten, versatz)
            with open(d / "index.txt", "w", encoding="ascii", newline="\n") as f:
                f.write(f"seiten {len(seiten)}\ninhalt {inhalt}\nversatz {versatz}\n")
                for nr in sorted(r):
                    f.write("raum %d %d %d %d\n" % (nr, *r[nr]))
            if "--nur-index" in sys.argv:
                print(f"Heft {heft}: {len(r)} Raeume zugeordnet")
                continue
            teile = 4
            ps = [subprocess.Popen(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(skript),
                                    "-Pdf", str(pdf.resolve()), "-Ziel", str(d.resolve()), "-Breite", str(BREITE),
                                    "-Teil", str(k), "-Teile", str(teile)]) for k in range(teile)]
            if any([p.wait() for p in ps]):
                sys.exit(f"{pdf.name}: Umwandeln fehlgeschlagen")
            n = len(list(d.glob("*.png")))
            mb = sum(p.stat().st_size for p in d.glob("*.png")) / 1e6
            print(f"Heft {heft}: {n} Seiten, {mb:.0f} MB, {len(r)} Raeume zugeordnet")
            if n != len(seiten):
                print(f"  Achtung: {len(seiten)} Seiten im Text, {n} Bilder")


if __name__ == "__main__":
    main()
