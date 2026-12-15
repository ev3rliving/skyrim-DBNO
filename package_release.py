"""Package DBNO 1.0.6 without changing the optional VCD patch."""
from pathlib import Path
import hashlib,json,zipfile,shutil
root=Path(__file__).resolve().parent
out=root/'dist/release/1.0.6'
out.mkdir(parents=True,exist_ok=True)
install=out/'SkyrimDBNO-1.0.6.zip'
shutil.copy2(root/'dist/SkyrimDBNO-1.0.6.zip',install)
with zipfile.ZipFile(install) as z:
    assert z.testzip() is None
    names={n.replace('\\','/'):n for n in z.namelist()}
    assert sum(n.endswith('.dll') for n in names)==1
    assert z.read(names['SKSE/Plugins/SkyrimDBNO.dll'])==(root/'build/SkyrimDBNO.dll').read_bytes()
files=[p for p in root.iterdir() if p.is_file() and p.suffix.lower() in {'.md','.txt','.ps1','.py'}]
files += [root/'CMakeLists.txt',root/'.gitignore',root/'.gitattributes']
for folder in ['src','tests','assets','cmake','vendor','patches','licenses','.github']:
    files.extend(p for p in (root/folder).rglob('*') if p.is_file())
source=out/'SkyrimDBNO-1.0.6-Source.zip'
manifest={}
with zipfile.ZipFile(source,'w',zipfile.ZIP_DEFLATED) as z:
    for p in sorted(set(files)):
        rel=p.relative_to(root)
        if any(part in {'.git','__pycache__'} for part in rel.parts):continue
        if p.suffix.lower() in {'.dll','.exe','.lib','.obj','.pdb','.zip','.log','.pyc'}:continue
        data=p.read_bytes();z.writestr(rel.as_posix(),data)
        manifest[rel.as_posix()]=hashlib.sha256(data).hexdigest()
    z.writestr('SOURCE-SHA256.json',json.dumps(manifest,indent=2))
with zipfile.ZipFile(source) as z:
    assert z.testzip() is None
    for name,digest in manifest.items():assert hashlib.sha256(z.read(name)).hexdigest()==digest
(out/'SHA256SUMS.txt').write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+p.name+'\n' for p in [install,source]),encoding='utf-8')
print('PASS: install archive, DLL and complete source manifest verified')
