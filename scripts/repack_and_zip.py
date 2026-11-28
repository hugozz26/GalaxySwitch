import sys
import os
import zipfile
import shutil
import subprocess
import importlib.util

def load_module(name, filepath):
    spec = importlib.util.spec_from_file_location(name, filepath)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module

def main():
    base_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
    
    # Dynamically load the modules
    wrap_kernel_mod = load_module('wrap_kernel', os.path.join(base_dir, 'scripts', 'wrap_kernel.py'))
    repack_boot_mod = load_module('repack_boot', os.path.join(base_dir, 'scripts', 'repack_boot.py'))

    mesosphere_bin = os.path.join(base_dir, 'out', 'mesosphere.bin')
    image_out = os.path.join(base_dir, 'out', 'Image')
    stock_boot = os.path.join(base_dir, 'backups', 'boot_stock.img')
    custom_boot = os.path.join(base_dir, 'out', 'horizon-mesosphere-boot.img')
    flashable_dir = os.path.join(base_dir, 'flashable')
    zip_out = os.path.join(base_dir, 'out', 'horizon-mesosphere-flash.zip')

    print("[repack_and_zip] Wrapping mesosphere.bin into Image...")
    wrap_kernel_mod.wrap_kernel(mesosphere_bin, image_out)

    print("[repack_and_zip] Repacking stock boot.img with custom Image...")
    repack_boot_mod.repack_boot(stock_boot, image_out, custom_boot)

    if '--boot-only' in sys.argv:
        print("[repack_and_zip] --boot-only specified; horizon-mesosphere-boot.img is ready!")
        return

    # Populate atmosphere/contents with compiled NSPs
    atmosphere_dir = os.path.join(base_dir, 'out', 'atmosphere')
    contents_dir = os.path.join(atmosphere_dir, 'contents')
    os.makedirs(contents_dir, exist_ok=True)

    nsp_mapping = {
        '0100000000000008': 'boot2.nsp',
        '010000000000000d': 'dmnt.nsp',
        '0100000000000017': 'cs.nsp',
        '0100000000000019': 'nvservices.nsp',
        '010000000000002b': 'erpt.nsp',
        '0100000000000032': 'eclct.stub.nsp',
        '0100000000000034': 'fatal.nsp',
        '0100000000000036': 'creport.nsp',
        '0100000000000037': 'ro.nsp',
        '0100000000000042': 'pgl.nsp',
        '0100000000000420': 'LogManager.nsp',
        '0100000000000421': 'memlet.nsp',
        '010000000000b240': 'htc.nsp',
        '010000000000d609': 'dmnt.gen2.nsp',
        '010000000000d623': 'TioServer.nsp',
    }

    strat_out = os.path.join(base_dir, 'out', 'stratosphere')
    print("[repack_and_zip] Packaging Atmosphere sysmodules into /atmosphere/contents/...")
    for prog_id, nsp_file in nsp_mapping.items():
        src = os.path.join(strat_out, nsp_file)
        if os.path.exists(src):
            dst_folder = os.path.join(contents_dir, prog_id)
            os.makedirs(dst_folder, exist_ok=True)
            shutil.copy2(src, os.path.join(dst_folder, 'exefs.nsp'))

    # Build stratosphere_core.romfs (for embedded fs.kip) and full stratosphere.romfs
    print("[repack_and_zip] Generating stratosphere_core.romfs and full stratosphere.romfs...")
    def to_wsl_path(win_path):
        p = win_path.replace('\\', '/')
        if len(p) >= 3 and p[1:3] == ':/':
            return f"/mnt/{p[0].lower()}/{p[3:]}"
        return p

    # 1. Build core romfs (embed all available sysmodules + qlaunch exefs.nsp)
    core_staging = os.path.join(base_dir, 'out', 'romfs_core_staging')
    shutil.rmtree(core_staging, ignore_errors=True)
    core_contents = os.path.join(core_staging, 'atmosphere', 'contents')
    os.makedirs(core_contents, exist_ok=True)
    for prog_id in sorted(os.listdir(contents_dir)):
        prog_dir = os.path.join(contents_dir, prog_id)
        if os.path.isdir(prog_dir):
            nsp_path = os.path.join(prog_dir, 'exefs.nsp')
            if os.path.exists(nsp_path):
                dst_prog_dir = os.path.join(core_contents, prog_id)
                os.makedirs(dst_prog_dir, exist_ok=True)
                shutil.copy2(nsp_path, os.path.join(dst_prog_dir, 'exefs.nsp'))

    core_romfs_out = os.path.join(atmosphere_dir, 'stratosphere_core.romfs')
    wsl_core_cmd = f'/opt/devkitpro/tools/bin/build_romfs "{to_wsl_path(core_staging)}" "{to_wsl_path(core_romfs_out)}"'
    subprocess.check_call(['wsl', 'bash', '-c', wsl_core_cmd])
    print(f"[repack_and_zip] stratosphere_core.romfs generated: {os.path.getsize(core_romfs_out)} bytes")

    # 2. Build full romfs
    romfs_staging = os.path.join(base_dir, 'out', 'romfs_staging')
    shutil.rmtree(romfs_staging, ignore_errors=True)
    shutil.copytree(atmosphere_dir, os.path.join(romfs_staging, 'atmosphere'), ignore=shutil.ignore_patterns('*.romfs'))

    romfs_out = os.path.join(atmosphere_dir, 'stratosphere.romfs')
    wsl_cmd = f'/opt/devkitpro/tools/bin/build_romfs "{to_wsl_path(romfs_staging)}" "{to_wsl_path(romfs_out)}"'
    subprocess.check_call(['wsl', 'bash', '-c', wsl_cmd])
    print(f"[repack_and_zip] stratosphere.romfs generated: {os.path.getsize(romfs_out)} bytes")

    # Also copy atmosphere contents into flashable zip structure
    flashable_atm = os.path.join(flashable_dir, 'atmosphere')
    if os.path.exists(flashable_atm):
        shutil.rmtree(flashable_atm)
    shutil.copytree(atmosphere_dir, flashable_atm)

    print("[repack_and_zip] Preparing flashable zip structure...")
    target_boot_in_zip = os.path.join(flashable_dir, 'boot.img')
    shutil.copy2(custom_boot, target_boot_in_zip)

    print(f"[repack_and_zip] Zipping files into {zip_out}...")
    with zipfile.ZipFile(zip_out, 'w', zipfile.ZIP_DEFLATED) as zipf:
        for root, dirs, files in os.walk(flashable_dir):
            for file in files:
                filepath = os.path.join(root, file)
                arcname = os.path.relpath(filepath, flashable_dir)
                zipf.write(filepath, arcname)

    print("[repack_and_zip] Cleaning up temporary files in flashable directory...")
    os.remove(target_boot_in_zip)
    if os.path.exists(flashable_atm):
        shutil.rmtree(flashable_atm)

    print("[repack_and_zip] Done! Flashable zip and atmosphere directory generated successfully.")

if __name__ == '__main__':
    main()
