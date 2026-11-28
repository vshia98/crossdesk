includes("minirtc")

-- Build the pinned MiniRTC translation unit with CrossDesk's endpoint policy.
-- Generated sources stay in the platform-specific build tree; the upstream
-- submodule and the copies shipped in source packages stay pristine.
target("pc")
    remove_files("minirtc/src/pc/peer_connection.cpp")
    add_includedirs(".", "../../libs/wire/include")
    on_load(function (target)
        import("core.base.bytes")
        local original = path.join(os.scriptdir(), "minirtc/src/pc/peer_connection.cpp")
        local source = io.readfile(original):gsub("\r\n", "\n")
        assert(hash.sha256(bytes(source)) == "32fb0ad02cf08773ba88c4277065c5240a0db7c32100accc4f0e173daa7a5ad3",
               "Review the MiniRTC signaling and ICE endpoint checks for the new peer_connection.cpp")
        source = source:replace("ParseSignalServerAddress(cfg_signal_server_ip_)",
                                "crossdesk::AllowedSignalAddress(cfg_signal_server_ip_)", {plain = true})
        local forced = "  if ((info.turn_mode == MiniRtcTurnMode::MiniRtcTurnForceUdp"
        source = source:replace(forced, "  crossdesk::FilterIceServers(config);\n" .. forced, {plain = true})
        source = '#include "minirtc_network_policy.h"\n' .. source
        local generated = path.absolute(path.join(target:autogendir(), "crossdesk", "peer_connection.cpp"))
        if not os.isfile(generated) or io.readfile(generated) ~= source then
            os.mkdir(path.directory(generated))
            io.writefile(generated, source)
        end
        target:add("files", generated)
    end)
target_end()

if os.isfile(path.join(os.scriptdir(), "tests/minirtc_network_policy_test.cpp")) then
    target("minirtc_network_policy_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++17")
        add_files("tests/minirtc_network_policy_test.cpp")
        add_includedirs(".", "../../libs/wire/include", "minirtc/src/common",
                        "minirtc/src/ice", "minirtc/src/api")
        add_packages("nlohmann_json")
    target_end()
end
