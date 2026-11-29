#pragma once
#include "library_catalog_shortcuts.h"

#ifdef __linux__
namespace library_catalog::local_games {
  inline std::string command(const std::string &target) { return "polaris --catalog-local-game "+target; }

#ifdef POLARIS_BUILD_GIO
  inline bool launch_shortcut(GAppInfo *app) {
    // A D-Bus application can receive Activate after the synchronous launch call returns.
    // Keep this short-lived dispatcher around until GIO has the activation result.
    auto *context = g_main_context_new();
    g_main_context_push_thread_default(context);
    std::optional<bool> launched;
    g_app_info_launch_uris_async(app, nullptr, nullptr, nullptr,
      [](GObject *source, GAsyncResult *result, gpointer user_data) {
        auto &outcome = *static_cast<std::optional<bool> *>(user_data);
        outcome = g_app_info_launch_uris_finish(G_APP_INFO(source), result, nullptr);
      }, &launched);
    while (!launched.has_value()) {
      g_main_context_iteration(context, TRUE);
    }
    g_main_context_pop_thread_default(context);
    g_main_context_unref(context);
    return *launched;
  }
#endif

  inline void validate_or_launch(const json &binding,const std::string &target,const fs::path &home,bool launch) {
    const auto source=field_text(binding,"source");
    require(valid_digest(target) && home.is_absolute(),"No reviewed local game is available.");
    if (source=="rom-folders") {
      auto args=rom_arguments(binding,target,home);
      if (launch) {
        std::vector<char *> argv;
        for (auto &arg : args) argv.push_back(arg.data());
        argv.push_back(nullptr);
        ::execv(argv[0],argv.data());
        throw std::invalid_argument("The selected emulator could not start.");
      }
      return;
    }
#ifdef POLARIS_BUILD_GIO
    if (source=="linux-game-shortcuts") {
      auto entry=read_menu_entry(home,field_text(binding,"desktop_id"));
      require(entry && entry->record.target==target && entry->record.binding==binding,"The game shortcut changed or is unavailable. Review it again.");
      if (launch) require(launch_shortcut(G_APP_INFO(entry->app.get())),"The game shortcut could not start.");
      return;
    }
#endif
    throw std::invalid_argument("This game source is unavailable on this host.");
  }

  inline int dispatch(const char *target) {
    try {
      const char *value=std::getenv("POLARIS_SAVED_LOCAL_GAME");
      const char *home=std::getenv("HOME");
      if (!value || !home || std::string_view(value).size()>16384) return 2;
      const auto binding=json::parse(value);
      ::unsetenv("POLARIS_SAVED_LOCAL_GAME");
      validate_or_launch(binding,target,home,true);
      return 0;
    } catch (const std::exception &) { return 2; }
  }

  inline json proposals(const package &pkg,const fs::path &home,const json &saved,json &warnings,std::string &state,
                        std::map<std::string,json> &bindings) {
    const auto id=field_text(pkg.info,"id");
    std::vector<candidate> found;
    if (id=="rom-folders") found=rom_games(pkg,home,warnings,state);
#ifdef POLARIS_BUILD_GIO
    else if (id=="linux-game-shortcuts") found=menu_games(home,saved,id,warnings,state);
#endif
    else throw std::invalid_argument("This game source is unavailable.");
    json records=json::array();
    for (auto &game : found) {
      const auto record=id+":"+game.target;
      if (id=="rom-folders") {
        // A matching pre-catalog emulator row or a separately imported Eden
        // game keeps its original route, ownership and player metadata.
        const auto file=field_text(game.binding,"file");
        if (std::any_of(saved.begin(),saved.end(),[&](const auto &app){
          return field_text(app,"rom-path")==file || (app.contains("catalog-eden-file") && field_text(app.at("catalog-eden-file"),"file")==file);
        })) continue;
      }
      json launch {{"action",id=="rom-folders" ? "rom-file" : "menu-shortcut"},{"target",game.target},{"installation",game.install}};
      records.push_back({{"source_id",id},{"record_id",record},{"title",game.title},{"launch",std::move(launch)},
                         {"legacy",std::move(game.details)},{"input_revision",digest(game.binding.dump())}});
      bindings.emplace(record,std::move(game.binding));
    }
    return records;
  }
} // namespace library_catalog::local_games
#endif
