// Installed identities come from Lutris's games table, not runner YAML. The
// optional Linux adapter uses the stable SQLite 3 runtime ABI; other sources
// and the host itself do not require an installed Lutris or SQLite SDK.
#pragma once

#include "library_catalog_linux_inputs.h"
#ifdef __linux__
#include <dlfcn.h>
#include <memory>

namespace library_catalog {
  namespace lutris_db {
    struct database;
    struct statement;
    struct sqlite_api {
      void *library = ::dlopen("libsqlite3.so.0", RTLD_NOW | RTLD_LOCAL);
      template<class T> T symbol(const char *name) const {
        return library ? reinterpret_cast<T>(::dlsym(library, name)) : nullptr;
      }
      int (*open)(const char *, database **, int, const char *) = symbol<decltype(open)>("sqlite3_open_v2");
      int (*close)(database *) = symbol<decltype(close)>("sqlite3_close");
      int (*prepare)(database *, const char *, int, statement **, const char **) = symbol<decltype(prepare)>("sqlite3_prepare_v2");
      int (*finish)(statement *) = symbol<decltype(finish)>("sqlite3_finalize");
      int (*step)(statement *) = symbol<decltype(step)>("sqlite3_step");
      int (*type)(statement *, int) = symbol<decltype(type)>("sqlite3_column_type");
      long long (*integer)(statement *, int) = symbol<decltype(integer)>("sqlite3_column_int64");
      const unsigned char *(*text)(statement *, int) = symbol<decltype(text)>("sqlite3_column_text");
      int (*size)(statement *, int) = symbol<decltype(size)>("sqlite3_column_bytes");
      int (*limit)(database *, int, int) = symbol<decltype(limit)>("sqlite3_limit");
      void (*progress)(database *, int, int (*)(void *), void *) = symbol<decltype(progress)>("sqlite3_progress_handler");
      bool available() const { return open && close && prepare && finish && step && type && integer && text && size && limit && progress; }
      ~sqlite_api() { if (library) ::dlclose(library); }
    };
    inline bool untouched(const struct stat &a, const struct stat &b) {
      return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
             a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
    }
    inline void check_journals(int directory) {
      for (const auto *file : {"pga.db-wal","pga.db-journal"}) {
        struct stat st {};
        if (::fstatat(directory, file, &st, AT_SYMLINK_NOFOLLOW) == 0) {
          require(S_ISREG(st.st_mode) && st.st_size == 0, "Lutris is updating its library. Close Lutris and review again.");
        } else if (errno != ENOENT) throw std::system_error(errno,std::generic_category(),"Lutris database");
      }
    }
    // Lutris uses the data directory for settings if the old config directory
    // does not exist. Do not offer a stale default database when the player
    // has selected a different one, and never follow a path from this setting.
    template<class Observe>
    void require_default_database(const fs::path &config,const fs::path &data,Observe observe) {
      fs::path root=config;
      try { catalog_fd directory {open_catalog_path(config,true)}; }
      catch (const std::system_error &e) {
        if (e.code()!=std::errc::no_such_file_or_directory) throw;
        root=data;
      }
      const auto file=root/"lutris.conf";
      observe(file);
      std::string contents;
      try { contents=read_catalog_file(file,256*1024); }
      catch (const std::system_error &e) {
        if (e.code()==std::errc::no_such_file_or_directory) return;
        throw;
      }
      std::istringstream input(contents);
      bool check_continuation = false;
      for (std::string line; std::getline(input,line);) {
        const auto begin = line.find_first_not_of(" \t\r");
        if (begin == std::string::npos || line[begin] == '#' || line[begin] == ';') continue;
        require(!check_continuation || !begin, "The Lutris database location is ambiguous.");
        check_continuation = false;
        line.erase(0,begin);
        line.resize(line.find_last_not_of(" \t\r") + 1);
        const auto sep = line.find_first_of("=:");
        if (sep == std::string::npos) continue;
        auto key = line.substr(0,sep);
        key.erase(key.find_last_not_of(" \t")+1);
        for (auto &c : key) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        if (key != "pga_path") continue;
        check_continuation = true;
        const auto start = line.find_first_not_of(" \t",sep+1);
        require(start == std::string::npos || fs::path(line.substr(start)) == data/"pga.db",
                "Lutris uses a custom library database. Review the default library in Lutris first.");
      }
    }
    inline std::vector<json> installed(const fs::path &file, const std::string &install) {
      static const sqlite_api sql;
      require(sql.available(), "The SQLite runtime needed to read Lutris is unavailable.");
      catalog_fd dir {open_catalog_path(file.parent_path(),true)};
      catalog_fd fd {::openat(dir.fd,"pga.db",O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)};
      if (fd.fd < 0) throw std::system_error(errno,std::generic_category(),"Lutris database");
      struct stat start {}, end {};
      require(!::fstat(fd.fd,&start) && S_ISREG(start.st_mode) && start.st_size > 0 && start.st_size <= 64*1024*1024,
              "The Lutris database is empty, unavailable or too large.");
      check_journals(dir.fd);
      const auto uri = "file:/proc/self/fd/" + std::to_string(fd.fd) + "?mode=ro&immutable=1";
      database *raw = nullptr;
      const int open_result = sql.open(uri.c_str(), &raw, 0x1 | 0x40 | 0x8000, nullptr); // READONLY, URI, PRIVATECACHE
      std::unique_ptr<database,decltype(sql.close)> db(raw,sql.close);
      require(open_result == 0, "Cannot open the Lutris database read-only.");
      sql.limit(raw,0,1024*1024); // SQLITE_LIMIT_LENGTH
      sql.limit(raw,2,128);       // SQLITE_LIMIT_COLUMN
      int budget = 2000;
      sql.progress(raw,1000,[](void *v) { return --*static_cast<int *>(v) <= 0 ? 1 : 0; }, &budget);
      const auto prepare = [&](const char *query) {
        statement *stmt = nullptr;
        const auto result = sql.prepare(raw,query,-1,&stmt,nullptr);
        std::unique_ptr<statement,decltype(sql.finish)> owned(stmt,sql.finish);
        require(result == 0, "Lutris's installed-game table is unavailable.");
        return owned;
      };
      auto trust = prepare("PRAGMA trusted_schema=OFF");
      require(sql.step(trust.get()) == 101, "Cannot restrict the Lutris database reader.");
      auto schema = prepare("SELECT 1 FROM sqlite_schema WHERE name='games' AND type='table' AND upper(substr(sql,1,12))='CREATE TABLE'");
      require(sql.step(schema.get()) == 100, "Lutris's installed-game table is unavailable.");
      auto query = prepare("SELECT id,name,slug,configpath FROM main.games WHERE installed=1 ORDER BY id LIMIT 4097");
      auto *row = query.get();
      const auto string_at = [&](int column, int max) -> std::string {
        if (sql.type(row,column) != 3 || sql.size(row,column) > max) return {};
        const auto *bytes = sql.text(row,column);
        return bytes ? std::string(reinterpret_cast<const char *>(bytes),sql.size(row,column)) : std::string{};
      };
      std::vector<json> games;
      unsigned count = 0;
      for (;;) {
        const int rc = sql.step(row);
        if (rc == 101) break;
        require(rc == 100 && ++count <= 4096, "The Lutris library changed or exceeds the review limit.");
        const auto id = sql.integer(row,0);
        const auto title = string_at(1,256), slug = string_at(2,256), config = string_at(3,256);
        if (sql.type(row,0) != 1 || id <= 0 || !linux_source_text(title,256) ||
            !game_library::is_lutris_slug_safe(slug) || !linux_source_text(config,256) ||
            config == "." || config == ".." || config.find_first_of("/\\") != std::string::npos) continue;
        const auto number = std::to_string(id);
        // Config identity distinguishes a replacement which reused an integer ID.
        // Never open a path, command or executable obtained from a database row.
        games.push_back({{"source","lutris"},{"install",install},{"name",title},{"slug",slug},{"game_id",number},
                         {"identity",digest(json::array({install,number,slug,config}).dump())}});
      }
      check_journals(dir.fd);
      require(!::fstatat(dir.fd,"pga.db",&end,AT_SYMLINK_NOFOLLOW) && untouched(start,end),
              "The Lutris library changed. Review again.");
      return games;
    }
  } // namespace lutris_db
} // namespace library_catalog
#endif
