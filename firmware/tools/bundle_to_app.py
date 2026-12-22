"""
After every successful build, copy the DFU package and version.json into
app/assets/firmware/, so the app always bundles the latest firmware.
"""

import os
import shutil

Import("env")


def bundle_to_app(source, target, env):
    build_dir = env.subst("$BUILD_DIR")
    assets_dir = os.path.join(env.subst("$PROJECT_DIR"), "..", "app", "assets", "firmware")
    os.makedirs(assets_dir, exist_ok=True)
    for name in ("firmware_tapdancer.zip", "version.json"):
        shutil.copyfile(os.path.join(build_dir, name), os.path.join(assets_dir, name))
    print(f"Bundled firmware into {os.path.normpath(assets_dir)}")


env.AddPostAction("$BUILD_DIR/${PROGNAME}.zip", bundle_to_app)
