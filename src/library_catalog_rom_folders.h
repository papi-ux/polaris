// Player-selected Linux ROM folders. Enumerate direct filenames only; the
// installed emulator and its arguments are determined by the host preset.
#pragma once
#include "library_catalog_eden.h"
#include "library_catalog_rom_browser.h"

#ifdef __linux__
#include <elf.h>
#include <array>
#include <cstring>
#include <type_traits>
namespace library_catalog::local_games {
  struct preset {
    const char *id, *system_name, *runtime_name, *system, *binary, *flatpak, *core;
    std::vector<std::string> flags, extensions;
    std::string label() const { return std::string(system_name) + " · " + runtime_name; }
  };

  inline const std::vector<preset> &presets() {
    static const std::vector<preset> list {
      {"snes-snes9x","Super Nintendo","RetroArch (Snes9x)","snes","retroarch","org.libretro.RetroArch","snes9x_libretro.so",{}, {".sfc",".smc"}},
      {"genesis-plus-gx","Sega Genesis / Mega Drive","RetroArch (Genesis Plus GX)","genesis","retroarch","org.libretro.RetroArch","genesis_plus_gx_libretro.so",{}, {".md",".gen",".bin"}},
      {"mgba-gba","Game Boy Advance","mGBA","gba","mgba-qt","io.mgba.mGBA","",{"-f"},{".gba"}},
      {"mgba-gb","Game Boy","mGBA","gb","mgba-qt","io.mgba.mGBA","",{"-f"},{".gb"}},
      {"mgba-gbc","Game Boy Color","mGBA","gbc","mgba-qt","io.mgba.mGBA","",{"-f"},{".gbc"}},
      {"dolphin-gc","GameCube","Dolphin","gc","dolphin-emu","org.DolphinEmu.dolphin-emu","",{"-b","-e"},{".gcm",".iso",".rvz",".gcz"}},
      {"dolphin-wii","Wii","Dolphin","wii","dolphin-emu","org.DolphinEmu.dolphin-emu","",{"-b","-e"},{".wbfs",".iso",".rvz"}},
      {"duckstation","PlayStation","DuckStation","psx","duckstation-qt","org.duckstation.DuckStation","",{"-batch","-fullscreen"},{".chd",".pbp"}},
      {"pcsx2","PlayStation 2","PCSX2","ps2","pcsx2-qt","net.pcsx2.PCSX2","",{"-batch","-fullscreen"},{".iso",".cso",".chd"}},
      {"ppsspp","PlayStation Portable","PPSSPP","psp","PPSSPPSDL","org.ppsspp.PPSSPP","",{},{".iso",".cso",".chd",".pbp"}},
      {"cemu","Wii U","Cemu","wiiu","Cemu","info.cemu.Cemu","",{"-f","-g"},{".wua",".wud",".wux"}},
      {"eden","Nintendo Switch","Eden","switch","eden","dev.eden_emu.eden","",{"-f","-g"},{".nro",".nsp",".xci"}}
    };
    return list;
  }

  inline const preset &find_preset(const std::string &id) {
    for (const auto &p : presets()) if (id == p.id) return p;
    throw std::invalid_argument("Choose a supported system and emulator.");
  }

  inline fs::path installed_binary(std::string_view binary) {
    std::istringstream path(std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin");
    for (std::string dir; std::getline(path,dir,':');) {
      if (!fs::path(dir).is_absolute()) continue;
      const auto file = fs::path(dir)/binary;
      struct stat st {};
      if (!::stat(file.c_str(),&st) && S_ISREG(st.st_mode) && !::access(file.c_str(),X_OK)) return file;
    }
    return {};
  }

  inline std::vector<fs::path> flatpak_roots(const fs::path &home) {
    const char *data = std::getenv("XDG_DATA_HOME");
    const auto user = std::getenv("HOME") && home==std::getenv("HOME") && data && fs::path(data).is_absolute() ? fs::path(data) : home/".local/share";
    return {user/"flatpak","/var/lib/flatpak"};
  }

  inline bool flatpak_installed(const fs::path &home, const std::string &app) {
    for (const auto &root : flatpak_roots(home)) {
      struct stat st {};
      if (!::stat((root/"app"/app/"current/active/metadata").c_str(),&st) && S_ISREG(st.st_mode)) return true;
    }
    return false;
  }

  struct emulator {
    fs::path executable, core;
    bool ready() const { return !executable.empty(); }
  };

  // A shared library with the expected filename can belong to another program.
  // Inspect the exported Libretro ABI without loading the player's library.
  template<class Section, class Symbol, class Header>
  inline bool exports_libretro(int fd, const struct stat &st, const Header &elf) {
    const auto fits = [&](uint64_t offset,uint64_t length) {
      return offset<=static_cast<uint64_t>(st.st_size) && length<=static_cast<uint64_t>(st.st_size)-offset;
    };
    if (!elf.e_shnum || elf.e_shnum>4096 || elf.e_shentsize!=sizeof(Section)) return false;
    const auto bytes=elf.e_shnum*sizeof(Section);
    if (!fits(elf.e_shoff,bytes)) return false;
    std::vector<Section> sections(elf.e_shnum);
    if (::pread(fd,sections.data(),bytes,elf.e_shoff)!=static_cast<ssize_t>(bytes)) return false;
    for (const auto &symbols : sections) {
      if (symbols.sh_type!=SHT_DYNSYM || symbols.sh_entsize!=sizeof(Symbol) || symbols.sh_link>=sections.size()) continue;
      const auto &names=sections[symbols.sh_link];
      if (names.sh_type!=SHT_STRTAB || !names.sh_size || names.sh_size>8*1024*1024 ||
          !symbols.sh_size || symbols.sh_size>8*1024*1024 || symbols.sh_size%sizeof(Symbol) ||
          !fits(names.sh_offset,names.sh_size) || !fits(symbols.sh_offset,symbols.sh_size)) continue;
      std::string strings(names.sh_size,'\0');
      std::vector<Symbol> entries(symbols.sh_size/sizeof(Symbol));
      if (::pread(fd,strings.data(),strings.size(),names.sh_offset)!=static_cast<ssize_t>(strings.size()) ||
          ::pread(fd,entries.data(),symbols.sh_size,symbols.sh_offset)!=static_cast<ssize_t>(symbols.sh_size)) continue;
      constexpr std::array<std::string_view,4> required {"retro_api_version","retro_init","retro_load_game","retro_run"};
      std::array<bool,required.size()> found {};
      for (const auto &sym : entries) {
        if (sym.st_shndx==SHN_UNDEF || sym.st_name>=strings.size() || ELF64_ST_TYPE(sym.st_info)!=STT_FUNC ||
            (ELF64_ST_BIND(sym.st_info)!=STB_GLOBAL && ELF64_ST_BIND(sym.st_info)!=STB_WEAK)) continue;
        const auto tail=std::string_view(strings).substr(sym.st_name);
        for (size_t i=0;i<required.size();++i) {
          const auto name=required[i];
          if (tail.size()>name.size() && tail[name.size()]=='\0' && tail.starts_with(name)) found[i]=true;
        }
      }
      if (std::all_of(found.begin(),found.end(),[](bool present){return present;})) return true;
    }
    return false;
  }
  inline bool installed_core(const fs::path &file) {
    catalog_fd fd {::open(file.c_str(),O_RDONLY|O_NONBLOCK|O_CLOEXEC)};
    struct stat st {};
    if (fd.fd<0 || ::fstat(fd.fd,&st) || !S_ISREG(st.st_mode)) return false;
    using header = std::conditional_t<sizeof(void*)==8,Elf64_Ehdr,Elf32_Ehdr>;
    header elf {};
    if (::pread(fd.fd,&elf,sizeof(elf),0)!=sizeof(elf) || std::memcmp(elf.e_ident,ELFMAG,SELFMAG) ||
        elf.e_ident[EI_CLASS]!=(sizeof(void*)==8 ? ELFCLASS64 : ELFCLASS32) || elf.e_type!=ET_DYN ||
        elf.e_ident[EI_VERSION]!=EV_CURRENT || !elf.e_phnum || elf.e_ehsize!=sizeof(elf)) return false;
#if defined(__x86_64__)
    if (elf.e_machine!=EM_X86_64) return false;
#elif defined(__aarch64__)
    if (elf.e_machine!=EM_AARCH64) return false;
#elif defined(__i386__)
    if (elf.e_machine!=EM_386) return false;
#elif defined(__arm__)
    if (elf.e_machine!=EM_ARM) return false;
#endif
    using section=std::conditional_t<sizeof(void*)==8,Elf64_Shdr,Elf32_Shdr>;
    using symbol=std::conditional_t<sizeof(void*)==8,Elf64_Sym,Elf32_Sym>;
    return exports_libretro<section,symbol>(fd.fd,st,elf);
  }

  inline emulator installed_emulator(const fs::path &home, const preset &p, const std::string &install) {
    const bool flatpak = install == "flatpak";
    require(flatpak || install == "native", "Choose a native or Flatpak installation.");
    fs::path program = installed_binary(flatpak ? "flatpak" : p.binary);
    if (!flatpak && program.empty() && std::string_view(p.binary) == "Cemu") program = installed_binary("cemu");
    if (!flatpak && program.empty() && std::string_view(p.binary) == "PPSSPPSDL") program = installed_binary("PPSSPPQt");
    if (program.empty() || (flatpak && !flatpak_installed(home,p.flatpak))) return {};
    if (!*p.core) return {program,{}};
    const auto config = flatpak ? home/".var/app/org.libretro.RetroArch/config" : source_xdg_root(home,"XDG_CONFIG_HOME",".config");
    std::vector<fs::path> cores {config/"retroarch/cores"};
    if (!flatpak) {
      for (const auto *dir : {"/usr/lib64/libretro","/usr/lib/libretro","/usr/lib/x86_64-linux-gnu/libretro","/usr/lib/aarch64-linux-gnu/libretro"})
        cores.emplace_back(dir);
    }
    for (const auto &dir : cores) {
      const auto file = dir/p.core;
      if (installed_core(file)) return {program,file};
    }
    return {};
  }

  inline bool supported_rom(const fs::path &file, const preset &p) {
    auto ext = file.extension().string();
    for (auto &c : ext) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c-'A'+'a');
    return std::find(p.extensions.begin(),p.extensions.end(),ext) != p.extensions.end();
  }

  // This folder comes from the signed-in player's explicit choice, not from
  // another application's config. Custom mount points such as /srv/games are valid.
  inline bool allowed_folder(const fs::path &folder,const fs::path &home) {
    if (eden_folder_allowed(folder,home)) return true;
    if (!folder.is_absolute() || folder==folder.root_path() || folder!=folder.lexically_normal() ||
        !linux_source_text(folder.string(),4096)) return false;
    for (const auto &part : folder.relative_path()) if (part.empty() || part.string().starts_with('.')) return false;
    const auto under=[](const fs::path &file,const fs::path &parent) {
      const auto rel=file.lexically_relative(parent);
      return !rel.empty() && *rel.begin()!="..";
    };
    if (under(home,folder) || folder=="/mnt" || folder=="/media" || folder=="/srv") return false;
    for (const auto *system : {"/boot","/dev","/etc","/home","/proc","/root","/run","/sys","/tmp","/usr","/var","/bin","/sbin","/lib","/lib64"})
      if (under(folder,system)) return false;
    return true;
  }

  inline std::string folder_key(const fs::path &dir,const std::string &preset_id,const std::string &install) {
    return digest(json::array({"rom-folder-v1",dir.string(),preset_id,install}).dump());
  }

  inline bool same_folder(int fd,const json &folder) {
    struct stat st {};
    return !::fstat(fd,&st) && folder.at("device")==st.st_dev && folder.at("inode")==st.st_ino;
  }

  inline json manage_folders(registry &catalog,const json &body,const fs::path &home) {
    const auto action = field_text(body,"action");
    require(field_text(body,"id")=="rom-folders","Choose the installed ROM Folders source.");
    if (action=="rom-folders") only_keys(body,{"action","id"});
    else if (action=="browse-rom-folders") only_keys(body,{"action","id","root","segments"});
    else if (action=="add-rom-folder") only_keys(body,{"action","id","revision","path","preset","installation"});
    else if (action=="remove-rom-folder") only_keys(body,{"action","id","revision","folder"});
    else throw std::invalid_argument("Unknown ROM folder action.");
    const auto policy = catalog.snapshot();
    const auto owner = policy->packages.find("rom-folders");
    require(!home.empty() && owner != policy->packages.end() && owner->second.active() && owner->second.info.at("api")==9,
            "Connect ROM Folders and allow access first.");
    if (action == "browse-rom-folders") {
      auto page = rom_browser::browse(home, body);
      page["selectable"] = page.contains("path") && allowed_folder(page.at("path").get<std::string>(), home);
      require(catalog.snapshot()->revision == policy->revision, "ROM Folders access changed. Open the folder picker again.");
      return page;
    }
    if (action == "add-rom-folder") {
      auto text = label(body.at("path"),4096);
      fs::path dir = emulator_library::expand_home(text,home.string());
      while (!dir.empty() && dir!=dir.root_path() && dir.filename().empty()) dir=dir.parent_path();
      const auto id = label(body.at("preset"),64), install = label(body.at("installation"),16);
      const auto &p = find_preset(id);
      require(allowed_folder(dir,home),"Choose a specific game folder in your home or on a game drive.");
      require(installed_emulator(home,p,install).ready(),"The selected emulator or core is missing. Install it in your emulator first.");
      catalog_fd folder {open_catalog_path(dir,true)};
      struct stat st {};
      require(!::fstat(folder.fd,&st), "The folder is unavailable. Check its location and permissions.");
      const json binding {{"path",dir.string()},{"preset",id},{"installation",install},{"device",st.st_dev},{"inode",st.st_ino}};
      catalog.set_rom_folder(body.at("revision"),folder_key(dir,id,install),&binding);
    } else if (action == "remove-rom-folder") {
      catalog.set_rom_folder(body.at("revision"),field_text(body,"folder"),nullptr);
    }
    const auto current = catalog.snapshot();
    const auto &pkg = current->packages.at("rom-folders");
    require(pkg.active(), "ROM folder access has changed.");
    json options = json::array(), folders = json::array();
    for (const auto &p : presets()) for (const auto *install : {"native","flatpak"})
      options.push_back({{"id",p.id},{"label",p.label()},{"installation",install},{"available",installed_emulator(home,p,install).ready()}});
    for (const auto &[key,folder] : pkg.rom_folders.items())
      folders.push_back({{"id",key},{"path",folder.at("path")},{"preset",folder.at("preset")},{"installation",folder.at("installation")}});
    return {{"revision",current->revision},{"presets",options},{"folders",folders}};
  }

  inline std::string rom_target(const fs::path &path,const std::string &preset_id,const std::string &install) {
    return digest(json::array({"rom-game-v1",path.string(),preset_id,install}).dump());
  }

  inline json file_stamp(const struct stat &st) {
    return json::array({st.st_dev,st.st_ino,st.st_size,st.st_ctim.tv_sec,st.st_ctim.tv_nsec});
  }

  struct candidate {
    std::string target, title, install;
    json details, binding;
  };

  inline std::vector<candidate> rom_games(const package &pkg,const fs::path &home,json &warnings,std::string &state) {
    std::vector<candidate> rows;
    size_t remaining = 8192;
    state = pkg.rom_folders.empty() ? "unconfigured" : "missing";
    unsigned position = 0;
    for (const auto &[key,folder] : pkg.rom_folders.items()) {
      ++position;
      try {
        const fs::path dir = folder.at("path").get<std::string>();
        const std::string preset_id = folder.at("preset"), install = folder.at("installation");
        const auto &p = find_preset(preset_id);
        require(allowed_folder(dir,home) && key==folder_key(dir,preset_id,install),"Re-add this game folder.");
        require(installed_emulator(home,p,install).ready(),"The selected emulator or core is unavailable.");
        catalog_fd directory {open_catalog_path(dir,true)};
        require(same_folder(directory.fd,folder),"This folder changed. Remove it and approve its new location.");
        const auto names = catalog_directory_names_at(directory.fd,remaining);
        remaining -= names.size();
        state = "available";
        for (const auto &name : names) {
          const auto file = dir/name;
          if (name.starts_with('.') || !linux_source_text(name,256) || !supported_rom(file,p)) continue;
          struct stat st {};
          if (::fstatat(directory.fd,name.c_str(),&st,AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
          const auto edition = file.stem().string();
          if (!linux_source_text(edition,240)) continue;
          const auto target = rom_target(file,preset_id,install);
          json details {{"source","rom-folders"},{"system",p.system},{"edition",edition},{"preset_label",p.label()},
                        {"folder_number",position},{"folder_name",dir.filename().string()},{"file_type",file.extension().string()},
                        {"readable",::faccessat(directory.fd,name.c_str(),R_OK,AT_EACCESS)==0}};
          json binding {{"source","rom-folders"},{"file",file.string()},{"preset",preset_id},{"installation",install},{"stamp",file_stamp(st)}};
          rows.push_back({target,edition,install,std::move(details),std::move(binding)});
        }
      } catch (const std::exception &) {
        if (warnings.size() < 32) warnings.push_back("Folder "+std::to_string(position)+" is unavailable. Check the drive, folder permissions, and installed emulator or core.");
      }
    }
    return rows;
  }

  inline std::vector<std::string> rom_arguments(const json &binding,const std::string &target,const fs::path &home) {
    const fs::path file = binding.at("file").get<std::string>();
    const std::string preset_id = binding.at("preset"), install = binding.at("installation");
    const auto &p = find_preset(preset_id);
    require(allowed_folder(file.parent_path(),home) && supported_rom(file,p) && target==rom_target(file,preset_id,install),
            "The saved game no longer matches its folder and system.");
    catalog_fd directory {open_catalog_path(file.parent_path(),true)};
    struct stat st {};
    require(!::fstatat(directory.fd,file.filename().c_str(),&st,AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode) &&
            binding.at("stamp")==file_stamp(st),"The saved file changed. Review it again.");
    require(!::faccessat(directory.fd,file.filename().c_str(),R_OK,AT_EACCESS),"The emulator needs read access to the saved game file.");
    const auto installed = installed_emulator(home,p,install);
    require(installed.ready(),"The selected emulator or core is missing.");
    std::vector<std::string> args {installed.executable.string()};
    if (install == "flatpak") args.insert(args.end(),{"run","--file-forwarding",p.flatpak});
    if (*p.core) args.insert(args.end(),{"-L",installed.core.string()});
    args.insert(args.end(),p.flags.begin(),p.flags.end());
    if (install == "flatpak") args.emplace_back("@@");
    args.push_back(file.string());
    if (install == "flatpak") args.emplace_back("@@");
    return args;
  }
} // namespace library_catalog::local_games
#endif
