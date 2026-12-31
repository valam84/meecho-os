#!/usr/bin/env python3
"""Write minix/rust/files/app/src/texts.rs: rustyfiles' own messages in English
and Russian, for the crates of external/mit/rustyfiles, whose texts are Turkish
keys.  Run after port/files-import.sh:

    port/files-texts.py /path/to/rustyfiles
"""
import json, pathlib, re, sys

here = pathlib.Path(__file__).resolve().parent.parent
dist = here / "external/mit/rustyfiles/dist/crates"
locales = pathlib.Path(sys.argv[1]) / "crates/rf-app/locales"
source = {e["key"]: e for e in json.loads((locales / "_source.json").read_text())}
russian = json.loads((locales / "ru-RU.json").read_text())

# What the locales have not got (it is newer than they are, or comes in parts).
OURS = {
    "Arşiv değişti veya okunamıyor. Değişiklikler kaydedilmedi ({path})":
        ("The archive has changed or cannot be read. Nothing was saved ({path})",
         "Архив изменился или не читается. Изменения не сохранены ({path})"),
    "Arşivde “{path}” adında hem dosya hem klasör var. Hiçbir öğe yeniden adlandırılmadı. İki öğeyi ayrı gösteren bir program kullanın.":
        ("The archive has both a file and a folder named “{path}”. Nothing was renamed.",
         "В архиве есть и файл, и папка «{path}». Ничего не переименовано."),
    "Arşivde “{path}” adında hem dosya hem klasör var. Hiçbir şey silinmedi. İki öğeyi ayrı gösteren bir program kullanın.":
        ("The archive has both a file and a folder named “{path}”. Nothing was deleted.",
         "В архиве есть и файл, и папка «{path}». Ничего не удалено."),
}

keys = set()
for f in dist.rglob("*.rs"):
    for m in re.finditer(r'\btr\("((?:[^"\\]|\\.)*)"\)', f.read_text()):
        keys.add(json.loads('"' + m.group(1) + '"'))

out = ["// Made by port/files-texts.py out of rustyfiles' locales (MIT).", "",
       "/// Turkish key, English, Russian; sorted.", "pub const TEXTS: &[(&str, &str, &str)] = &["]
lost = []
for k in sorted(keys, key=lambda k: k.encode()):
    e = source.get(k)
    if e is None and k in OURS:
        e = {"en": OURS[k][0], "id": None}
        russian[None] = OURS[k][1]
    if e is None:
        lost.append(k)
        continue
    q = lambda s: json.dumps(s, ensure_ascii=False)
    out.append(f"    ({q(k)}, {q(e['en'])}, {q(russian.get(e['id']) or e['en'])}),")
out.append("];")
(here / "minix/rust/files/app/src/texts.rs").write_text("\n".join(out) + "\n")
print(len(keys), "texts;", len(lost), "without a translation:", *lost, sep="\n  ")
