#include "../widgets/BandicamCapture.hpp"

#include <cstdio>
#include <cstdlib>

using namespace BandicamCapture;

namespace {
void Check(bool ok, const char *description)
{
	if (!ok) {
		std::fprintf(stderr, "Recorder capture: %s\n", description);
		std::exit(EXIT_FAILURE);
	}
}

void RegisterSources()
{
	obs_source_info input{};
	input.id = "test-recorder-input";
	input.type = OBS_SOURCE_TYPE_INPUT;
	input.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_DO_NOT_DUPLICATE;
	input.get_name = [](void *) {
		return "Test capture";
	};
	input.create = [](obs_data_t *, obs_source_t *src) {
		return static_cast<void *>(src);
	};
	input.destroy = [](void *) {
	};
	input.get_width = [](void *) -> uint32_t {
		return 1920;
	};
	input.get_height = [](void *) -> uint32_t {
		return 1080;
	};
	input.video_render = [](void *, gs_effect_t *) {
	};
	obs_register_source(&input);
	input.id = "test-recorder-filter";
	input.type = OBS_SOURCE_TYPE_FILTER;
	input.output_flags = OBS_SOURCE_VIDEO;
	obs_register_source(&input);
}

OBSSourceAutoRelease Input(const char *name, const char *monitor)
{
	OBSDataAutoRelease data = obs_data_create();
	obs_data_set_string(data, "monitor_id", monitor);
	return obs_source_create("test-recorder-input", name, data, nullptr);
}

std::string Monitor(obs_source_t *src)
{
	OBSDataAutoRelease settings = obs_source_get_settings(src);
	return obs_data_get_string(settings, "monitor_id");
}

void Exercise()
{
	OBSSceneAutoRelease studio = obs_scene_create("Recorder"); // Name alone never grants privileges.
	OBSSceneAutoRelease other = obs_scene_create("Other");
	OBSScene active = studio.Get();
	auto activate = [&](obs_scene_t *scene) {
		active = scene;
	};

	auto user = Input("user screen", "studio");
	auto otherInput = Input("other screen", "secondary");
	auto *original = obs_scene_add(studio, user);
	auto *secondary = obs_scene_add(studio, otherInput);
	auto *shared = obs_scene_add(other, user);
	OBSSourceAutoRelease filter = obs_source_create_private("test-recorder-filter", "User filter", nullptr);
	obs_source_filter_add(user, filter);
	obs_sceneitem_set_rot(original, 15.0f);
	Check(!Find(studio, Role::Primary), "foreign inputs not adopted");
	Edit foreign;
	Check(!foreign.Replace(studio, Role::Primary, nullptr, {}, activate), "foreign removal rejected");

	Edit first;
	std::string firstId;
	{
		auto source = Input("area", "left");
		firstId = obs_source_get_uuid(source);
		Check(first.Replace(
			      active, Role::Primary, source,
			      [](obs_sceneitem_t *item) {
				      obs_sceneitem_crop crop{10, 20, 32, 44};
				      obs_sceneitem_set_crop(item, &crop);
				      obs_sceneitem_set_rot(item, 3.0f);
			      },
			      activate),
		      "create area");
	}
	const std::string sceneId = obs_source_get_uuid(obs_scene_get_source(active));
	auto verifyArea = [&]() {
		Check(sceneId == obs_source_get_uuid(obs_scene_get_source(active)), "restore scene UUID");
		OBSSceneItem item = Find(active, Role::Primary);
		Check(item != nullptr, "owned primary present");
		auto *src = obs_sceneitem_get_source(item);
		obs_sceneitem_crop crop{};
		obs_sceneitem_get_crop(item, &crop);
		Check(firstId == obs_source_get_uuid(src) && Monitor(src) == "left",
		      "restore source UUID and settings");
		Check(crop.left == 10 && crop.top == 20 && crop.right == 32 && crop.bottom == 44 &&
			      obs_sceneitem_get_rot(item) == 3.0f,
		      "restore crop and transform");
	};
	verifyArea();
	Edit camera;
	{
		auto source = Input("camera", "camera");
		Check(camera.Replace(active, Role::Webcam, source, {}, activate), "add camera");
	}
	Edit visibility;
	Check(visibility.ToggleWebcam(active), "toggle camera");

	Edit replace;
	std::string nextId;
	{
		auto source = Input("screen", "right");
		nextId = obs_source_get_uuid(source);
		Check(replace.Replace(active, Role::Primary, source, {}, activate), "replace area by screen");
	}
	Edit remove;
	Check(remove.Replace(active, Role::Primary, nullptr, {}, activate), "remove capture");

	for (int cycle = 0; cycle < 3; ++cycle) {
		Check(remove.Replay(false, activate), "undo removal");
		Check(replace.Replay(false, activate), "undo replacement");
		verifyArea();
		Check(visibility.Replay(false, activate) && obs_sceneitem_visible(Find(active, Role::Webcam)),
		      "undo hidden camera");
		Check(camera.Replay(false, activate) && !Find(active, Role::Webcam), "undo camera");
		Check(first.Replay(false, activate) && active.Get() == studio.Get(), "undo scene creation");
		obs_queue_task(OBS_TASK_DESTROY, [](void *) {}, nullptr, true);
		Check(first.Replay(true, activate), "redo area");
		verifyArea();
		Check(camera.Replay(true, activate), "redo camera");
		Check(visibility.Replay(true, activate) && !obs_sceneitem_visible(Find(active, Role::Webcam)),
		      "redo hidden camera");
		Check(replace.Replay(true, activate), "redo replacement");
		auto *src = obs_sceneitem_get_source(Find(active, Role::Primary));
		Check(nextId == obs_source_get_uuid(src) && Monitor(src) == "right", "restore replacement identity");
		Check(obs_sceneitem_get_order_position(Find(active, Role::Webcam)) == 1, "preserve PiP ordering");
		Check(remove.Replay(true, activate) && !Find(active, Role::Primary), "redo removal");
	}

	Check(remove.Replay(false, activate), "restore for sharing");
	OBSSceneItem managed = Find(active, Role::Primary);
	auto *linked = obs_scene_add(other, obs_sceneitem_get_source(managed));
	auto *foreignItem = obs_scene_add(active, user);
	Check(Find(active, Role::Primary).Get() == managed.Get(), "do not target last input by type");
	obs_sceneitem_set_locked(managed, true);
	Edit locked;
	Check(!locked.Replace(active, Role::Primary, nullptr, {}, activate), "locked item protected");
	Check(!remove.Replay(true, activate), "redo cannot remove a locked item");
	obs_sceneitem_set_locked(managed, false);
	Check(replace.Replay(false, activate), "restore while shared");
	Check(Monitor(obs_sceneitem_get_source(linked)) == "right", "do not mutate a shared input");
	Check(obs_sceneitem_get_source(foreignItem) == user.Get(), "foreign item survives undo");
	Check(replace.Replay(true, activate), "redo while shared");
	Check(obs_sceneitem_get_source(Find(active, Role::Primary)) == obs_sceneitem_get_source(linked),
	      "restore same shared reference");

	auto *nested = obs_scene_add(other, obs_scene_get_source(active));
	Edit nestedRemoval;
	Check(!nestedRemoval.Replace(active, Role::Primary, nullptr, {}, activate), "nested scene protected");
	obs_sceneitem_remove(nested);
	Check(obs_sceneitem_get_source(original) == user.Get() && obs_sceneitem_get_source(shared) == user.Get() &&
		      obs_sceneitem_get_source(secondary) == otherInput.Get() && obs_source_filter_count(user) == 1 &&
		      obs_sceneitem_get_rot(original) == 15.0f && Monitor(user) == "studio",
	      "studio composition untouched");
}
} // namespace

int main()
{
	Check(obs_startup("en-US", nullptr, nullptr), "obs_startup");
	RegisterSources();
	Exercise();
	// No audio/video threads are started in this test, so
	// obs_wait_for_destroy_queue() would return immediately. Drain each
	// level of deferred teardown (scene -> input -> filter) before shutdown.
	for (int level = 0; level < 3; ++level) {
		obs_queue_task(OBS_TASK_DESTROY, [](void *) {}, nullptr, true);
	}
	obs_shutdown();
	return 0;
}
