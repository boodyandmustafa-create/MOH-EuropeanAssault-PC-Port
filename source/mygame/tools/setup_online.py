"""Generate online resources exclusively from the player's own extracted USA disc."""
from pathlib import Path
import sys, tempfile, traceback, os, shutil
import lan_menu, lan_hd

def setup():
    root=Path.cwd()
    data=root/'game'/'DATA'
    src=data/'SHARED'/'UI'/'FE'/'mohfe.viv'
    with tempfile.TemporaryDirectory(dir=root,prefix='online-setup-') as tmp:
        temp=Path(tmp)
        for seat,role in enumerate(('host','join','third','fourth')):
            lan_menu.build(src,temp/f'lan_{role}.viv',seat)
        lan_menu.build(src,temp/'lan_menu.viv')
        if not (root/'lan_hd').exists():
            lan_hd.build(data,temp/'lan_hd')
            if len(list((temp/'lan_hd').glob('*_level_a.str')))!=15:
                raise RuntimeError("Expected 15 multiplayer levels in game/DATA/2")
        for item in temp.iterdir():
            if item.name=='lan_menu.viv':continue
            dst=root/item.name
            if item.is_dir() and dst.exists():
                shutil.copytree(item,dst,dirs_exist_ok=True)
            else: os.replace(item,dst)
        os.replace(temp/'lan_menu.viv',root/'lan_menu.viv')
        (root/'lan_host'/'menu-v4.ready').touch()

if __name__=='__main__':
    try: setup()
    except Exception:
        try:
            Path('online_setup_error.txt').write_text(traceback.format_exc(),encoding='utf-8')
        except OSError:
            # Protected or read-only installation. Let the launcher explain.
            sys.exit(2)
        sys.exit(1)
