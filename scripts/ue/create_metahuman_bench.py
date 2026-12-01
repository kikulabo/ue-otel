# Creates /Game/OtelBench/Lvl_MetaHumanBench: the engine's default template level (floor, sky, light)
# with a fixed camera (PlayerStart + plain GameModeBase) looking at N MetaHumans standing close in front of it.
#
# Run from the editor (Python Editor Script Plugin enabled) via scripts/New-MetaHumanBench.ps1, which passes:
#   OTEL_BENCH_METAHUMAN   content folder of an assembled MetaHuman, e.g. /Game/MetaHumans/Ada
#   OTEL_BENCH_COUNT       how many copies to place (default 1)
#   OTEL_BENCH_DISTANCE    cm from the camera to the MetaHumans (default 150)
#   OTEL_BENCH_EYE_HEIGHT  camera height in cm (default 150)
# ASCII-only on purpose.
import os
import unreal

LEVEL_PATH = "/Game/OtelBench/Lvl_MetaHumanBench"
TEMPLATE_PATH = "/Engine/Maps/Templates/Template_Default"


def log(message):
    unreal.log("[OtelBench] " + message)


def find_metahuman_class(folder):
    # Assembled MetaHumans come as <folder>/BP_<Name>.
    for asset_path in unreal.EditorAssetLibrary.list_assets(folder, recursive=False, include_folder=False):
        name = asset_path.split("/")[-1].split(".")[0]
        if name.startswith("BP_"):
            blueprint_class = unreal.EditorAssetLibrary.load_blueprint_class(asset_path.split(".")[0])
            if blueprint_class:
                return asset_path.split(".")[0], blueprint_class
    raise RuntimeError("No BP_* blueprint found in " + folder)


def main():
    folder = os.environ.get("OTEL_BENCH_METAHUMAN", "").rstrip("/")
    count = int(os.environ.get("OTEL_BENCH_COUNT", "1"))
    distance = float(os.environ.get("OTEL_BENCH_DISTANCE", "150"))
    eye_height = float(os.environ.get("OTEL_BENCH_EYE_HEIGHT", "150"))
    if not folder:
        raise RuntimeError("OTEL_BENCH_METAHUMAN is not set")

    blueprint_path, blueprint_class = find_metahuman_class(folder)
    log("MetaHuman blueprint: " + blueprint_path)

    level_editor = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)

    if unreal.EditorAssetLibrary.does_asset_exist(LEVEL_PATH):
        level_editor.load_level(TEMPLATE_PATH)  # cannot delete the level that is open
        unreal.EditorAssetLibrary.delete_asset(LEVEL_PATH)
    if not level_editor.new_level_from_template(LEVEL_PATH, TEMPLATE_PATH):
        raise RuntimeError("Could not create " + LEVEL_PATH)

    # A plain GameModeBase (invisible DefaultPawn, no third-person character in the way): the camera sits at the
    # PlayerStart, at about head height, looking along +X at MetaHumans DISTANCE cm ahead, facing it, 80 cm apart.
    # Close enough that the first MetaHuman fills the view (face + upper body), like a video-call style shot.
    world = unreal.EditorLevelLibrary.get_editor_world()
    world.get_world_settings().set_editor_property("default_game_mode", unreal.GameModeBase.static_class())

    for existing in actors.get_all_level_actors():
        if isinstance(existing, unreal.PlayerStart):
            actors.destroy_actor(existing)
    actors.spawn_actor_from_class(unreal.PlayerStart, unreal.Vector(0.0, 0.0, eye_height), unreal.Rotator(roll=0.0, pitch=0.0, yaw=0.0))

    for index in range(count):
        offset_y = (index - (count - 1) / 2.0) * 80.0
        actor = actors.spawn_actor_from_class(blueprint_class, unreal.Vector(distance, offset_y, 0.0), unreal.Rotator(roll=0.0, pitch=0.0, yaw=90.0))  # MetaHuman meshes face +Y; yaw 90 turns them to -X, toward the camera
        actor.set_actor_label("MetaHuman_%02d" % index)
    log("Placed %d MetaHuman(s) %d cm in front of the camera" % (count, distance))

    if not level_editor.save_current_level():
        raise RuntimeError("Could not save " + LEVEL_PATH)
    log("Saved " + LEVEL_PATH)


try:
    main()
    log("DONE")
except Exception as error:  # report and still quit, so the wrapper script never hangs
    unreal.log_error("[OtelBench] FAILED: " + str(error))
finally:
    unreal.SystemLibrary.quit_editor()
