# Turns a MetaHuman Character asset (made with the in-engine MetaHuman Creator, UE 5.6+) into an assembled
# MetaHuman blueprint that create_metahuman_bench.py can place in a level:
#   1. auto-rig the face        (Epic cloud service; signs in with the editor's Epic account)
#   2. download texture sources (Epic cloud service)
#   3. assemble with the Optimized pipeline into <OTEL_MH_OUTPUT>/<character name>/BP_<character name>
#
# Run from the editor (Python Editor Script Plugin + MetaHuman Creator enabled, MetaHuman Creator Core Data
# installed through the Epic Games Launcher) via scripts/Build-MetaHuman.ps1, which passes:
#   OTEL_MH_CHARACTER   MetaHuman Character asset, e.g. /Game/MH_Bench (created if it does not exist)
#   OTEL_MH_OUTPUT      folder for the assembled MetaHuman (default /Game/MetaHumans)
#   OTEL_MH_QUALITY     LOW / MEDIUM / HIGH (default MEDIUM)
#   OTEL_MH_RIG         FULL (joints + blend shapes, like "Create Full Rig") or JOINTS (default FULL)
# ASCII-only on purpose.
import os
import unreal


def log(message):
    unreal.log("[OtelMH] " + message)


def load_or_create(asset_path):
    character = unreal.load_asset(asset_path)
    if character:
        return character
    package_path, asset_name = asset_path.rsplit("/", 1)
    log("creating " + asset_path)
    asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
    character = asset_tools.create_asset(
        asset_name=asset_name,
        package_path=package_path,
        asset_class=unreal.MetaHumanCharacter,
        factory=unreal.new_object(type=unreal.MetaHumanCharacterFactoryNew))
    if not character:
        raise RuntimeError("could not create " + asset_path)
    return character


def main():
    asset_path = os.environ.get("OTEL_MH_CHARACTER", "/Game/MH_Bench").split(".")[0]
    output = os.environ.get("OTEL_MH_OUTPUT", "/Game/MetaHumans").rstrip("/")
    quality = getattr(unreal.MetaHumanQualityLevel, os.environ.get("OTEL_MH_QUALITY", "MEDIUM").upper())
    # C++ JointsAndBlendShapes; the Python spelling differs between docs and versions, so accept both.
    rig_names = ["JOINTS_ONLY"] if os.environ.get("OTEL_MH_RIG", "FULL").upper() == "JOINTS" \
        else ["JOINTS_AND_BLEND_SHAPES", "JOINTS_AND_BLENDSHAPES"]
    rig_type = next(getattr(unreal.MetaHumanRigType, n) for n in rig_names if hasattr(unreal.MetaHumanRigType, n))

    character = load_or_create(asset_path)
    subsystem = unreal.get_editor_subsystem(unreal.MetaHumanCharacterEditorSubsystem)
    if not subsystem.try_add_object_to_edit(character):
        raise RuntimeError("could not open " + asset_path + " for editing (is it open in another editor?)")

    try:
        log("auto-rigging (%s), this calls the Epic cloud service..." % rig_type)
        rig = unreal.MetaHumanCharacterAutoRiggingRequestParams()
        rig.blocking = True
        rig.report_progress = False
        rig.rig_type = rig_type
        subsystem.request_auto_rigging(character, rig)
        # Save after each cloud step so a later failure does not throw the cloud results away.
        unreal.EditorAssetLibrary.save_loaded_asset(character, only_if_is_dirty=False)

        log("downloading texture sources...")
        textures = unreal.MetaHumanCharacterTextureRequestParams()
        textures.blocking = True
        textures.report_progress = False
        subsystem.request_texture_sources(character, textures)
        log("high resolution textures: %s" % character.has_high_resolution_textures)
        unreal.EditorAssetLibrary.save_loaded_asset(character, only_if_is_dirty=False)

        if not subsystem.can_build_meta_human(character, True):
            raise RuntimeError("the character cannot be assembled yet (see the LogMetaHuman errors above)")

        log("assembling (Optimized, %s) into %s ..." % (quality, output))
        build = unreal.MetaHumanCharacterEditorBuildParameters()
        build.pipeline_type = unreal.MetaHumanDefaultPipelineType.OPTIMIZED
        build.pipeline_quality = quality
        build.absolute_build_path = output
        build.common_folder_path = output + "/Common"
        try:
            subsystem.build_meta_human(character=character, params=build)
        except RuntimeError as error:
            # UE 5.8: copying the shared face Control Rigs into Common logs "Cannot break link ..." errors,
            # which Python surfaces as an exception even though the log then says the assembly succeeded.
            # Carry on; the BP_* check below decides whether it really worked.
            unreal.log_warning("[OtelMH] build reported errors (checking the result anyway): " + str(error).splitlines()[0])
    finally:
        if subsystem.is_object_added_for_editing(character):
            subsystem.remove_object_to_edit(character)

    unreal.EditorAssetLibrary.save_loaded_asset(character, only_if_is_dirty=True)
    unreal.EditorAssetLibrary.save_directory(output, only_if_is_dirty=True, recursive=True)

    folder = output + "/" + asset_path.rsplit("/", 1)[1]
    blueprints = [p.split(".")[0] for p in unreal.EditorAssetLibrary.list_assets(folder, recursive=False, include_folder=False)
                  if p.split("/")[-1].startswith("BP_")]
    if not blueprints:
        raise RuntimeError("assembly finished but no BP_* was found in " + folder)
    log("assembled: " + blueprints[0])
    log("FOLDER " + folder)


try:
    main()
    log("DONE")
except Exception as error:  # report and still quit, so the wrapper script never hangs
    unreal.log_error("[OtelMH] FAILED: " + str(error))
finally:
    unreal.SystemLibrary.quit_editor()
