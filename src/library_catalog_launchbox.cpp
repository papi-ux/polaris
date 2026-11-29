#include "library_catalog_launchbox.h"

#if defined(__linux__) && defined(POLARIS_BUILD_GIO)
#include <glib.h>
#include <sstream>
#include <utility>

namespace library_catalog::launchbox {
  namespace {
    using art_import::reviews;
    using chars = std::unique_ptr<gchar, decltype(&g_free)>;
    constexpr size_t xml_limit = 24 * 1024 * 1024;
    constexpr size_t image_limit = 8 * 1024 * 1024;

    struct folder {
      fs::path path;
      dev_t device;
      ino_t inode;
      std::vector<std::string> platforms;
    };
    struct game {
      std::string title, detail, guid, filename;
      std::set<std::string> aliases;
      json fields = json::object();
    };
    struct platform {
      folder location;
      std::string file;
      std::vector<game> games;
      std::map<std::string, size_t> owners, game_ids;
      std::map<std::string, std::vector<json>> pictures;
      bool media_limited = false;
    };
    struct matches {
      std::string library;
      std::vector<size_t> indices;
    };
    struct entry {
      folder location;
      std::string key, title, detail;
      json fields, images;
    };
    reviews<folder> folders;
    reviews<std::shared_ptr<const platform>, 2> libraries;
    reviews<matches, 128> searches;
    reviews<entry, 64> records;

    std::string folded(const std::string &text) {
      if (!g_utf8_validate(text.c_str(), text.size(), nullptr)) return {};
      chars lower(g_utf8_casefold(text.c_str(), text.size()), g_free);
      chars normalized(g_utf8_normalize(lower.get(), -1, G_NORMALIZE_DEFAULT_COMPOSE), g_free);
      return normalized.get();
    }

    bool component(const std::string &name) {
      return contract::display_text(name, 255) && name.front() != '.' &&
        name.find_first_of("/\\") == name.npos;
    }

    // Traverse only literal or directory-enumerated components beneath this open root.
    int child(int root, const fs::path &relative, bool directory) {
      catalog_fd current {::fcntl(root, F_DUPFD_CLOEXEC, 0)};
      for (auto it = relative.begin(); it != relative.end(); ++it) {
        if (!component(it->string())) return -1;
        const int flags = directory || std::next(it) != relative.end() ? O_DIRECTORY : O_NONBLOCK;
        const int next = ::openat(current.fd, it->c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | flags);
        if (next < 0) return -1;
        ::close(current.fd);
        current.fd = next;
      }
      return std::exchange(current.fd, -1);
    }

    int reopen(const folder &location) {
      catalog_fd root;
      try { root.fd = open_catalog_path(location.path, true); }
      catch (const std::system_error &) { throw std::invalid_argument("The LaunchBox folder is unavailable. Mount the drive and reopen the folder."); }
      struct stat st {};
      require(::fstat(root.fd, &st) == 0 && st.st_dev == location.device && st.st_ino == location.inode,
              "This LaunchBox folder changed. Open the folder again.");
      return std::exchange(root.fd, -1);
    }

    std::string clean(std::string_view input) {
      std::string out;
      bool space = false;
      for (const char c : input) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { space = true; continue; }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += c;
      }
      return out;
    }

    std::string title_filename(std::string title) {
      std::string filename;
      bool previous_invalid = false;
      for (char c : title) {
        const bool invalid = std::string_view("<>:\"/\\|?*'").find(c) != std::string_view::npos;
        if (!invalid || !previous_invalid) filename += invalid ? '_' : c;
        previous_invalid = invalid;
      }
      return folded(filename);
    }

    struct xml_reader {
      platform &output;
      std::map<std::string, std::string> values;
      std::string field;
      unsigned depth = 0;
      bool in_game = false, seen_root = false;

      void append_game() {
        const auto value = [&](const char *key, size_t limit) -> std::string {
          auto it = values.find(key);
          if (it == values.end()) return {};
          auto text = clean(it->second);
          return contract::display_text(text, limit) ? text : std::string();
        };
        game row;
        row.title = value("Title", 240);
        if (row.title.empty()) return;
        row.guid = value("ID", 36);
        if (!game_artwork::is_valid_uuid(row.guid)) row.guid.clear();
        else ++output.game_ids[folded(row.guid)];
        const auto field_value = [&](const char *key, const char *column, size_t limit) {
          auto v = value(key, limit);
          if (!v.empty()) row.fields[column] = std::move(v);
        };
        field_value("Notes", "description", 2800);
        field_value("Developer", "developer", 240);
        field_value("Publisher", "publisher", 240);
        field_value("Region", "region", 80);
        field_value("Platform", "platform", 80);
        field_value("MaxPlayers", "players", 40);
        if (field_text(row.fields, "players") == "0") row.fields.erase("players");
        std::istringstream genres(value("Genre", 1620));
        std::string genre;
        json list = json::array();
        while (std::getline(genres, genre, ';')) {
          const auto name = clean(genre);
          if (contract::display_text(name, 80) && std::find(list.begin(), list.end(), name) == list.end())
            list.push_back(name);
        }
        if (!list.empty() && list.size() <= 20) row.fields["genres"] = std::move(list);

        // ApplicationPath is text only. Retain the basename for a media alias
        // and edition label. No filesystem call ever receives the ROM path.
        const auto app = value("ApplicationPath", 4096);
        const auto leaf = app.substr(app.find_last_of("/\\") + 1);
        if (component(leaf)) row.filename = fs::path(leaf).stem().string();
        row.aliases.insert(title_filename(row.title));
        row.aliases.insert(folded(row.title));
        if (!row.filename.empty()) row.aliases.insert(folded(row.filename));
        for (const auto &alias : row.aliases) ++output.owners[alias];
        row.detail = fs::path(output.file).stem().string();
        for (const auto &part : {value("Version", 120), value("Region", 80), value("ReleaseDate", 32).substr(0, 4)})
          if (!part.empty()) row.detail += " · " + part;
        if (!row.filename.empty() && folded(row.filename) != folded(row.title)) row.detail += " · " + row.filename;
        output.games.push_back(std::move(row));
      }
    };

    void read_xml(platform &out, std::string input) {
      // LaunchBox commonly writes UTF-8 with a BOM. Also accept Windows UTF-16 exports.
      if (input.starts_with("\xff\xfe") || input.starts_with("\xfe\xff")) {
        gsize written = 0;
        chars utf8(g_convert(input.data() + 2, input.size() - 2, "UTF-8",
          input.starts_with("\xff\xfe") ? "UTF-16LE" : "UTF-16BE", nullptr, &written, nullptr), g_free);
        require(bool(utf8) && written <= xml_limit, "This platform file has an unsupported text encoding or is too large.");
        input.assign(utf8.get(), written);
      } else if (input.starts_with("\xef\xbb\xbf")) input.erase(0, 3);
      require(input.find("<!DOCTYPE") == input.npos, "Choose a local LaunchBox platform XML without a document type declaration.");
      xml_reader reader {out};
      static const std::set<std::string_view> wanted {
        "ID","Title","Notes","Developer","Publisher","Genre","MaxPlayers","Region","Platform","Version","ReleaseDate","ApplicationPath"
      };
      static const GMarkupParser parser {
        +[](GMarkupParseContext *, const gchar *name, const gchar **, const gchar **, gpointer data, GError **error) {
          auto &r = *static_cast<xml_reader *>(data);
          ++r.depth;
          if (r.depth > 32 || (r.depth == 1 && (r.seen_root || std::string_view(name) != "LaunchBox"))) {
            g_set_error_literal(error, G_MARKUP_ERROR, G_MARKUP_ERROR_INVALID_CONTENT, "Invalid platform document");
            return;
          }
          if (r.depth == 1) r.seen_root = true;
          if (r.depth == 2) {
            r.in_game = std::string_view(name) == "Game";
            r.values.clear();
          }
          if (r.depth == 3 && r.in_game && wanted.contains(name)) r.field = name;
        },
        +[](GMarkupParseContext *, const gchar *, gpointer data, GError **error) {
          auto &r = *static_cast<xml_reader *>(data);
          if (r.depth == 3) r.field.clear();
          if (r.depth == 2 && r.in_game) {
            if (r.output.games.size() >= 20000) {
              g_set_error_literal(error, G_MARKUP_ERROR, G_MARKUP_ERROR_INVALID_CONTENT, "Too many games");
              return;
            }
            r.append_game(); r.in_game = false;
          }
          --r.depth;
        },
        +[](GMarkupParseContext *, const gchar *text, gsize length, gpointer data, GError **) {
          auto &r = *static_cast<xml_reader *>(data);
          if (r.depth == 3 && !r.field.empty()) {
            auto &v = r.values[r.field];
            if (v.size() < 4097) v.append(text, std::min<size_t>(length, 4097 - v.size()));
          }
        }, nullptr, nullptr
      };
      std::unique_ptr<GMarkupParseContext, decltype(&g_markup_parse_context_free)> ctx(
        g_markup_parse_context_new(&parser, G_MARKUP_TREAT_CDATA_AS_TEXT, &reader, nullptr), g_markup_parse_context_free);
      require(g_markup_parse_context_parse(ctx.get(), input.data(), input.size(), nullptr) &&
              g_markup_parse_context_end_parse(ctx.get(), nullptr) && reader.seen_root,
              "This platform XML could not be read. Use a LaunchBox platform file with up to 20,000 games.");
    }

    // Only standard image type folders and one optional region below each.
    const std::pair<const char *, const char *> types[] = {
      {"Box - Front","poster"}, {"Box - Front - Reconstructed","poster"}, {"Fanart - Box - Front","poster"},
      {"Box - 3D","poster"}, {"Fanart - Background","hero"}, {"Screenshot - Gameplay","hero"}, {"Clear Logo","logo"}
    };
    void index_images(platform &out, int root) {
      size_t visited = 0;
      const auto base = fs::path("Images") / fs::path(out.file).stem();
      for (auto [type, role] : types) {
        const auto base_type = base / type;
        catalog_fd dir {child(root, base_type, true)};
        if (dir.fd < 0) continue;
        auto index = [&](int fd, const fs::path &relative, std::vector<std::string> *regions) {
          auto names = catalog_directory_names_at(fd, 50000);
          visited += names.size();
          require(visited <= 100000, "Too many pictures in this platform.");
          for (const auto &name : names) {
            if (!component(name)) continue;
            struct stat st {};
            if (::fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW)) continue;
            if (regions && S_ISDIR(st.st_mode)) { regions->push_back(name); continue; }
            const fs::path file(name);
            const auto ext = folded(file.extension().string());
            if (!S_ISREG(st.st_mode) || (ext != ".png" && ext != ".jpg" && ext != ".jpeg" && ext != ".webp")) continue;
            const auto path = relative / file;
            auto key = folded(file.stem().string());
            // A local game GUID is used for same-title editions. Only associate a
            // picture carrying a single, unique game ID within this platform.
            std::set<std::string> ids;
            for (size_t pos = 0; pos + 36 <= key.size(); ++pos) {
              if (key[pos + 8] != '-' || key[pos + 13] != '-' || key[pos + 18] != '-' || key[pos + 23] != '-') continue;
              const auto guid = key.substr(pos,36);
              if (out.game_ids.contains(guid)) ids.insert(guid);
            }
            if (ids.size() > 1) continue;
            if (!ids.empty()) key = "id:" + *ids.begin();
            out.pictures[key].push_back({
              {"role", role}, {"path", (base_type / path).generic_string()}, {"title", (fs::path(type) / path).generic_string()}
            });
          }
        };
        std::vector<std::string> regions;
        index(dir.fd, {}, &regions);
        for (const auto &region : regions) {
          catalog_fd sub {child(dir.fd, region, true)};
          if (sub.fd >= 0) index(sub.fd, region, nullptr);
        }
      }
    }

    json images(const platform &lib, const game &game) {
      std::set<std::string> keys;
      for (const auto &alias : game.aliases) {
        if (lib.owners.at(alias) == 1) keys.insert(alias);
      }
      if (!game.guid.empty() && lib.game_ids.at(folded(game.guid)) == 1) keys.insert("id:" + folded(game.guid));
      std::map<std::string,json> selected;
      for (const auto &key : keys) {
        auto collect = [&](const auto &it) {
          for (const auto &image : it->second) {
            require(selected.size() < 128, "Too many pictures match this game. Narrow the pictures in your LaunchBox folder.");
            selected.emplace(image.at("path").template get<std::string>(), image);
          }
        };
        if (auto exact = lib.pictures.find(key); exact != lib.pictures.end()) collect(exact);
        const auto prefix = key + "-";
        for (auto it = lib.pictures.lower_bound(prefix); it != lib.pictures.end() && it->first.starts_with(prefix); ++it) {
          const auto number = std::string_view(it->first).substr(prefix.size());
          // An exact filename belonging to another game wins over stripping its suffix.
          if (!lib.owners.contains(it->first) && !number.empty() && number.size() <= 8 &&
              number.find_first_not_of("0123456789") == number.npos) collect(it);
        }
      }
      auto result = json::array();
      for (auto &[path, image] : selected) result.push_back(std::move(image));
      return result;
    }

    std::string mime_type(const std::string &bytes, const fs::path &path) {
      const auto ext = folded(path.extension().string());
      if (ext == ".png") {
        validate_png(bytes);
        return "image/png";
      }
      if ((ext == ".jpg" || ext == ".jpeg") && bytes.size() > 16 && bytes.starts_with("\xff\xd8\xff") && bytes.ends_with("\xff\xd9"))
        return "image/jpeg";
      if (ext == ".webp" && bytes.size() > 20 && bytes.starts_with("RIFF") && bytes.compare(8, 4, "WEBP") == 0 &&
          (bytes.compare(12, 4, "VP8 ") == 0 || bytes.compare(12, 4, "VP8L") == 0 || bytes.compare(12, 4, "VP8X") == 0))
        return "image/webp";
      throw std::invalid_argument("This picture could not be read as a PNG, JPEG or WebP image.");
    }
  }

  std::string access_key(const state &policy, const json &request, const fs::path &profile) {
    const auto it = policy.packages.find(id);
    require(policy.error.empty() && field_text(request,"provider") == id && it != policy.packages.end() &&
            it->second.active() && it->second.info.value("import_source","") == "local-launchbox",
            "Connect LaunchBox Library and grant access in the Marketplace first.");
    require(request.at("revision") == policy.revision && request.at("package_digest") == it->second.info.at("digest"),
            "LaunchBox access changed. Refresh the source and open your folder again.");
    return digest(json::array({profile.string(), id, policy.revision, it->second.info.at("digest")}).dump());
  }

  json open_folder(const std::string &access, const json &request) {
    fs::path path = label(request.at("folder"), 4096);
    require(path.is_absolute() && std::find(path.begin(), path.end(), "..") == path.end(), "Use the full path to the LaunchBox folder.");
    path = path.lexically_normal();
    if (path.filename().empty()) path = path.parent_path();
    require(path != path.root_path(), "Enter the full LaunchBox folder path on the Polaris host.");
    try {
      catalog_fd root {open_catalog_path(path, true)};
      struct stat st {};
      require(::fstat(root.fd, &st) == 0, "This LaunchBox folder is unavailable.");
      folder result {path, st.st_dev, st.st_ino, {}};
      catalog_fd platforms {child(root.fd, "Data/Platforms", true)};
      require(platforms.fd >= 0, "Choose the LaunchBox folder containing Data/Platforms on this host.");
      for (const auto &name : catalog_directory_names_at(platforms.fd, 1024)) {
        const fs::path file(name);
        if (!component(name) || folded(file.extension().string()) != ".xml" || !component(file.stem().string())) continue;
        struct stat item {};
        if (!::fstatat(platforms.fd, name.c_str(), &item, AT_SYMLINK_NOFOLLOW) && S_ISREG(item.st_mode))
          result.platforms.push_back(name);
      }
      return {{"folder_token", folders.add(access, result)}, {"platforms", result.platforms}};
    } catch (const std::system_error &) {
      throw std::invalid_argument("This LaunchBox folder could not be opened. Mount the drive and use its full folder path on this host.");
    }
  }

  json open_platform(const std::string &access, const json &request) {
    auto result = std::make_shared<platform>();
    result->location = folders.get(access, request.at("folder_token"));
    result->file = label(request.at("platform"), 255);
    const auto &names = result->location.platforms;
    require(std::find(names.begin(), names.end(), result->file) != names.end(), "Choose a platform listed in this folder.");
    catalog_fd root {reopen(result->location)};
    catalog_fd xml {child(root.fd, fs::path("Data/Platforms") / result->file, false)};
    require(xml.fd >= 0, "The selected platform file is unavailable. Reopen your LaunchBox folder.");
    std::string bytes;
    try { bytes = read_catalog_descriptor(xml.fd, xml_limit); }
    catch (const std::exception &) { throw std::invalid_argument("Choose a readable platform XML file up to 24 MiB."); }
    read_xml(*result, std::move(bytes));
    try { index_images(*result, root.fd); }
    catch (const std::exception &) { result->pictures.clear(); result->media_limited = true; }
    for (size_t i = 0; i < result->games.size(); ++i) {
      auto &game = result->games[i];
      if (result->owners.at(title_filename(game.title)) > 1) game.detail += " · Entry " + std::to_string(i+1);
    }
    return {{"library", libraries.add(access, result)}, {"count", result->games.size()}, {"media_limited", result->media_limited}};
  }

  json search(const std::string &access, const art_import::scope &scope, const json &request) {
    const auto library = label(request.at("library"), 48);
    const auto lib = libraries.get(access, library);
    const auto query = folded(clean(label(request.at("query"), 240)));
    require(!query.empty(), "Enter a game title, edition or filename.");
    matches result {library, {}};
    json rows = json::array();
    bool more = false;
    for (size_t i = 0; i < lib->games.size(); ++i) {
      const auto &g = lib->games[i];
      if (folded(g.title + " " + g.detail).find(query) == std::string::npos) continue;
      if (rows.size() == 40) { more = true; break; }
      result.indices.push_back(i);
      rows.push_back({{"id", std::to_string(i)}, {"title",g.title}, {"detail",g.detail}});
    }
    return {{"search", searches.add(scope.source_generation, std::move(result))}, {"matches",rows}, {"more",more}};
  }

  json record(const std::string &access, const art_import::scope &scope, const json &request) {
    const auto result = searches.get(scope.source_generation, request.at("search"));
    const auto lib = libraries.get(access, result.library);
    const auto wanted = label(request.at("item"), 32);
    const auto it = std::find_if(result.indices.begin(), result.indices.end(), [&](size_t i){return std::to_string(i) == wanted;});
    require(it != result.indices.end(), "Choose an entry from your LaunchBox search.");
    const auto &g = lib->games[*it];
    auto art = images(*lib, g);
    std::string note;
    if (lib->media_limited) note = "The pictures folder was too large or unreadable. You can still review the game details.";
    else if (art.empty()) note = "No matching PNG, JPEG or WebP pictures in the standard image folders for this platform.";
    if (lib->owners.at(title_filename(g.title)) > 1)
      note += " Pictures shared by same-name editions are skipped. Use pictures named for the game file or its LaunchBox game ID.";
    const auto key = digest(json::array({lib->file, g.guid, *it, g.title}).dump());
    entry selected {lib->location,key,g.title,g.detail,g.fields,art};
    return {{"record", records.add(scope.source_generation, std::move(selected))}, {"fields",g.fields},
            {"images",art}, {"title",g.title}, {"detail",g.detail}, {"media_status",clean(note)}};
  }

  json fields(const art_import::scope &scope, const json &request) {
    return records.get(scope.source_generation, request.at("record")).fields;
  }

  art_import::proposal choose(const art_import::scope &scope, const json &request) {
    const auto record = records.get(scope.source_generation, request.at("record"));
    art_import::proposal proposal;
    auto credit = "Local LaunchBox library · " + record.title + " · " + record.detail;
    if (request.contains("field")) {
      proposal.field = label(request.at("field"), 32);
      require(record.fields.contains(proposal.field), "This entry does not have that game detail.");
      proposal.value = art_import::field_value(proposal.field, record.fields.at(proposal.field));
    } else {
      const auto &index = request.at("image_index");
      require(index.is_number_unsigned() && index.get<size_t>() < record.images.size(), "Choose a picture from this entry.");
      const auto &image = record.images.at(index.get<size_t>());
      proposal.role = image.at("role");
      art_import::available_role(scope, proposal.role);
      const fs::path relative = image.at("path").get<std::string>();
      catalog_fd root {reopen(record.location)};
      catalog_fd file {child(root.fd, relative, false)};
      require(file.fd >= 0, "This picture is missing. Reopen the platform to refresh the list.");
      try { proposal.bytes = read_catalog_descriptor(file.fd, image_limit); }
      catch (const std::exception &) { throw std::invalid_argument("Choose a readable picture up to 8 MiB."); }
      proposal.mime = mime_type(proposal.bytes, relative);
      credit += " · " + image.at("title").get<std::string>();
    }
    proposal.credit = art_import::credit(scope,record.key,credit);
    if (!proposal.role.empty()) proposal.credit["image_digest"] = digest(proposal.bytes);
    return proposal;
  }
}
#endif
