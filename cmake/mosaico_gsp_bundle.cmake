# The framework's GSP bundle, built by our own custom commands.
#
# The esp-gsp package's gsp_add_bundle() compiles and embeds in one step, with
# no hook between them, but the framework must replace gspc's glyph atlases
# with the glyph store's coverage before the bundle is embedded. The steps are:
#
#   1. link    tools/mosaico_scene_link.py merges the scene's fragments into
#              one scene, checks names, colours and text, and resolves fonts to
#              the proxy fonts (copied next to the linked scene);
#   2. compile gspc (the version pinned in tools/gsp_tools.lock.json, located
#              and hash-checked by tools/check_gsp_tools.py --locate; never
#              downloaded) with the profile, --disable-jpeg, --deployable and
#              --no-static-bake;
#   3. substitute  components/mosaico_fonts/tools/icon_font.py substitute puts
#              the glyph store's glyphs and icon masks into every font atlas
#              (components/mosaico_fonts/FONT-SOURCE.md, "The glyph store");
#   4. split   tools/mosaico_font_catalog.py runs gspc font-link twice: it moves
#              the conversation font's 3.7 MB pack (its label declares
#              `font_link: external`) into a catalog for the `font` partition,
#              and materializes the two back into one bundle for the simulator,
#              proving both carry the same glyph bytes (decision O13). A scene
#              without runtime conversation text is left whole, with an empty
#              catalog;
#   5. embed   (EMBED) the package's gsp_embed.S.in, with the generated headers
#              on the target's include path.
#
# The device build (mosaico_core) and the PC backend (sim/gsp) call it with the
# same scene, profile and flags, so both get the same bundle.
#
#   mosaico_gsp_add_bundle(SYMBOL <c identifier>
#       SCENE <scene.json> PROFILE <profile.yaml> OUTPUT_DIR <dir>
#       GSP_COMPONENT_DIR <esp-gsp package root> PYTHON <interpreter>
#       [TARGET <target> [EMBED]] [UNDERLAY <fragment.json>...]
#       [BUNDLE_TARGET <name>] [PRODUCT_MANIFEST <product.json>])
#
# UNDERLAY links fragments below the scene's own (a test's backdrop, such as
# the chrome gate's in sim/gsp); BUNDLE_TARGET names the bundle's target
# (default <SYMBOL>_gsp_bundle), so one project can build two bundles of the
# same symbol. MATERIALIZE takes the bundle with the catalog put back in (what
# the simulator loads) instead of the app bundle the device embeds;
# CATALOG_CAPACITY fails the build when the catalog outgrows its partition.
#
# Sets <SYMBOL>_BUNDLE (the app bundle, or the materialized one with
# MATERIALIZE), <SYMBOL>_FONT_CATALOG (the `font` partition's image),
# <SYMBOL>_FONT_CATALOG_REPORT, <SYMBOL>_GEN_DIR (the generated headers:
# <SYMBOL>_gsp.h and scene0/), <SYMBOL>_LINK_RECORD (the linker's label record)
# and <SYMBOL>_BUNDLE_TARGET (a target that produces them) in the caller's scope.

include_guard(GLOBAL)

get_filename_component(MOSAICO_GSP_FRAMEWORK_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# The pinned tool's path, or a configure error that says how to install it.
function(mosaico_gsp_locate_tool out_var product python)
    execute_process(
        COMMAND "${python}" "${MOSAICO_GSP_FRAMEWORK_ROOT}/tools/check_gsp_tools.py"
                --locate "${product}"
        RESULT_VARIABLE locate_result
        OUTPUT_VARIABLE locate_path
        ERROR_VARIABLE locate_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT locate_result EQUAL 0 OR NOT EXISTS "${locate_path}")
        message(FATAL_ERROR
            "mosaico GSP bundle: the pinned ${product} (tools/gsp_tools.lock.json) is not "
            "available: ${locate_error}\nThe build never downloads it. Install it with "
            "Espressif's esp-gsp-tools manager, which verifies the release signature, then "
            "configure again.")
    endif()
    set(${out_var} "${locate_path}" PARENT_SCOPE)
endfunction()

function(mosaico_gsp_add_bundle)
    cmake_parse_arguments(ARG "EMBED;MATERIALIZE;COMPRESS"
        "SYMBOL;SCENE;PROFILE;OUTPUT_DIR;GSP_COMPONENT_DIR;PYTHON;TARGET;BUNDLE_TARGET;CATALOG_CAPACITY;PRODUCT_MANIFEST"
        "UNDERLAY" ${ARGN})
    foreach(required IN ITEMS SYMBOL SCENE PROFILE OUTPUT_DIR GSP_COMPONENT_DIR PYTHON)
        if(NOT ARG_${required})
            message(FATAL_ERROR "mosaico_gsp_add_bundle: ${required} is required")
        endif()
    endforeach()
    if(NOT ARG_SYMBOL MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
        message(FATAL_ERROR "mosaico_gsp_add_bundle: SYMBOL must be a C identifier")
    endif()
    if(ARG_EMBED AND NOT ARG_TARGET)
        message(FATAL_ERROR "mosaico_gsp_add_bundle: EMBED needs a TARGET")
    endif()
    set(root "${MOSAICO_GSP_FRAMEWORK_ROOT}")
    set(gsp_dir "${ARG_GSP_COMPONENT_DIR}")
    get_filename_component(scene "${ARG_SCENE}" ABSOLUTE)
    get_filename_component(profile "${ARG_PROFILE}" ABSOLUTE)
    set(out "${ARG_OUTPUT_DIR}")

    # gspc must be the pinned binary and must pass the package's own
    # compatibility contract (formats, deployable metadata, runtime ABI).
    mosaico_gsp_locate_tool(gspc gspc "${ARG_PYTHON}")
    include("${gsp_dir}/cmake/gsp_compatibility.cmake")
    # The contract's values, again in this scope: gsp_compatibility.cmake is
    # include-guarded, and sim_bridge may have loaded it in its own directory.
    include("${gsp_dir}/cmake/gsp_compatibility_contract.cmake")
    esp_gsp_check_gspc("${gspc}" gspc_version)
    message(STATUS "mosaico GSP bundle ${ARG_SYMBOL}: ${gspc_version} (${gspc})")

    # gspc names its outputs after the screen, so the build graph reads it.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${scene}")
    file(READ "${scene}" scene_json)
    string(JSON screen ERROR_VARIABLE screen_error GET "${scene_json}" screen)
    if(screen_error)
        message(FATAL_ERROR "mosaico_gsp_add_bundle: no screen in ${scene}: ${screen_error}")
    endif()
    string(REGEX REPLACE "[^A-Za-z0-9_]+" "_" stem "${screen}")
    string(REGEX REPLACE "^_+|_+$" "" stem "${stem}")
    string(TOLOWER "${stem}" stem)

    set(scene_dir "${out}/scene")
    set(linked "${scene_dir}/${stem}.json")
    set(link_record "${scene_dir}/${stem}.link.json")
    set(product_record "${scene_dir}/${stem}.product.json")
    set(gen "${out}/gen")
    set(compiled "${out}/${ARG_SYMBOL}.gspc.gspb")
    set(bundle "${out}/${ARG_SYMBOL}.gspb")
    set(header "${gen}/${ARG_SYMBOL}_gsp.h")
    set(api_json "${gen}/${ARG_SYMBOL}_gsp.api.json")
    set(product_header "${gen}/${ARG_SYMBOL}_product.h")
    set(product_budget_report "${out}/${ARG_SYMBOL}_product_budget.json")
    set(scene_outputs "")
    foreach(suffix IN ITEMS .gsb _binds.h _actions.h _objects.h _templates.h .api.json
            .execution.json .manifest.md .gmd)
        list(APPEND scene_outputs "${gen}/scene0/${stem}${suffix}")
    endforeach()

    set(underlay_args "")
    set(underlays "")
    foreach(underlay IN LISTS ARG_UNDERLAY)
        get_filename_component(underlay "${underlay}" ABSOLUTE)
        list(APPEND underlay_args --underlay "${underlay}")
        list(APPEND underlays "${underlay}")
    endforeach()
    set(product_args "")
    set(product_inputs "")
    set(baseline_args "")
    if(ARG_PRODUCT_MANIFEST)
        get_filename_component(product_manifest "${ARG_PRODUCT_MANIFEST}" ABSOLUTE)
        set(product_args --product-manifest "${product_manifest}")
        set(product_inputs "${product_manifest}")
        # Measure the product's compiled tile-index growth against identical
        # system layers and N blank Home pages, rather than source object counts.
        set(baseline_dir "${out}/blank_home")
        set(baseline_linked "${baseline_dir}/scene/${stem}.json")
        set(baseline_gen "${baseline_dir}/gen")
        set(baseline_gsb "${baseline_gen}/scene0/${stem}.gsb")
        add_custom_command(
            OUTPUT "${baseline_gsb}"
            COMMAND "${ARG_PYTHON}" "${root}/tools/mosaico_scene_link.py" "${scene}"
                    ${underlay_args} ${product_args} ${MOSAICO_SETUP_SCENE_ARGS} --empty-product -o "${baseline_linked}"
            COMMAND "${gspc}" compile "${baseline_linked}" --profile "${profile}" --disable-jpeg
                    -o "${baseline_dir}/baseline.gspb" --gen-dir "${baseline_gen}"
                    --api-header "${baseline_gen}/baseline_gsp.h" --symbol baseline
                    --deployable --no-static-bake
            DEPENDS "${linked}" "${profile}" "${gspc}" "${root}/tools/mosaico_scene_link.py"
            COMMENT "Compiling the blank Home baseline for product tile budgets"
            VERBATIM)
        set(baseline_args --baseline-gsb "${baseline_gsb}")
    endif()
    add_custom_command(
        OUTPUT "${linked}" "${link_record}" "${product_record}" "${scene_dir}/text_fonts.json"
        COMMAND "${ARG_PYTHON}" "${root}/tools/mosaico_scene_link.py" "${scene}"
                ${underlay_args} ${product_args} ${MOSAICO_SETUP_SCENE_ARGS} -o "${linked}" --depfile "${out}/link.d"
        DEPENDS "${scene}" "${root}/tools/mosaico_scene_link.py" ${underlays} ${product_inputs}
        DEPFILE "${out}/link.d"
        COMMENT "Linking the GSP scene ${screen}"
        VERBATIM)
    # A fresh generation directory: gspc leaves nothing stale behind.
    add_custom_command(
        OUTPUT "${compiled}" "${header}" "${product_header}"
        BYPRODUCTS ${scene_outputs} "${api_json}"
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${gen}"
        COMMAND "${gspc}" compile "${linked}" --profile "${profile}" --disable-jpeg
                -o "${compiled}" --gen-dir "${gen}" --depfile "${out}/gspc.d"
                --api-header "${header}" --symbol "${ARG_SYMBOL}"
                --deployable --no-static-bake
        COMMAND "${ARG_PYTHON}" "${root}/tools/mosaico_scene_product_api.py"
                --record "${product_record}" --api-json "${api_json}" --header "${product_header}"
        DEPENDS "${linked}" "${product_record}" "${profile}" "${gspc}"
                "${root}/tools/mosaico_scene_product_api.py"
        DEPFILE "${out}/gspc.d"
        WORKING_DIRECTORY "${scene_dir}"
        COMMENT "gspc: compiling ${ARG_SYMBOL}"
        VERBATIM)
    set(font_tools "${root}/components/mosaico_fonts/tools")
    # The glyph store: every font the proxies stand for and every icon mask.
    file(GLOB store_files CONFIGURE_DEPENDS
        "${root}/components/mosaico_fonts/glyphs/*.mgf"
        "${root}/components/mosaico_core/assets/icons/masks/*.pgm")
    add_custom_command(
        OUTPUT "${bundle}" "${product_budget_report}"
        COMMAND "${ARG_PYTHON}" "${font_tools}/icon_font.py" substitute "${compiled}"
                --gen-dir "${gen}" -o "${bundle}" --api-json "${api_json}"
                --manifest "${scene_dir}/text_fonts.json"
        COMMAND "${ARG_PYTHON}" "${root}/tools/mosaico_scene_product_api.py"
                --record "${product_record}" --bundle "${bundle}"
                --gsb "${gen}/scene0/${stem}.gsb"
                --execution-json "${gen}/scene0/${stem}.execution.json"
                --gsp-component-dir "${gsp_dir}"
                ${baseline_args} --report "${product_budget_report}"
        DEPENDS "${compiled}" "${font_tools}/icon_font.py" "${font_tools}/gsp_fonts.py"
                "${font_tools}/gspc_format.py" "${font_tools}/glyph_store.py"
                "${root}/components/mosaico_fonts/gsp/proxy_manifest.json"
                "${root}/components/mosaico_fonts/gsp/icons/icon_manifest.json"
                "${root}/components/mosaico_core/assets/icons/manifest.json"
                "${root}/tools/mosaico_scene_product_api.py" "${product_record}" ${baseline_gsb}
                "${gsp_dir}/include/gsp/gsp_build_caps.h"
                "${gsp_dir}/cmake/gsp_build_caps.cmake"
                ${store_files}
        COMMENT "Substituting the glyph store's glyphs into ${ARG_SYMBOL}"
        VERBATIM)
    # 5. split: the conversation font's pack is 3.7 MB and its label declares
    #    `font_link: external`, so gspc font-link moves it out of the bundle into
    #    a catalog for the `font` partition, and puts the two back together
    #    (--materialize) for the simulator, which loads one bundle. The tool
    #    proves both carry the same glyph bytes (tools/mosaico_font_catalog.py).
    set(app "${out}/${ARG_SYMBOL}.app.gspb")
    set(catalog "${out}/${ARG_SYMBOL}_fonts.gspb")
    set(materialized "${out}/${ARG_SYMBOL}.materialized.gspb")
    set(catalog_report "${out}/${ARG_SYMBOL}_fonts.json")
    set(capacity_args "")
    if(ARG_CATALOG_CAPACITY)
        set(capacity_args --capacity "${ARG_CATALOG_CAPACITY}")
    endif()
    add_custom_command(
        OUTPUT "${app}" "${catalog}" "${materialized}" "${catalog_report}"
        COMMAND "${ARG_PYTHON}" "${root}/tools/mosaico_font_catalog.py" "${bundle}"
                --gspc "${gspc}" --app "${app}" --catalog "${catalog}"
                --materialized "${materialized}" --link-record "${link_record}"
                --report "${catalog_report}"
                ${capacity_args}
        DEPENDS "${bundle}" "${link_record}" "${gspc}" "${root}/tools/mosaico_font_catalog.py"
                "${font_tools}/gspc_format.py"
        COMMENT "Splitting ${ARG_SYMBOL} into an app bundle and a font catalog"
        VERBATIM)
    # The simulator has no catalog option, so it runs the materialized bundle;
    # the device embeds the app bundle and maps the catalog from `font`.
    set(used "${app}")
    if(ARG_MATERIALIZE)
        set(used "${materialized}")
    endif()

    set(bundle_target "${ARG_SYMBOL}_gsp_bundle")
    if(ARG_BUNDLE_TARGET)
        set(bundle_target "${ARG_BUNDLE_TARGET}")
    endif()
    add_custom_target(${bundle_target}
        DEPENDS "${used}" "${catalog}" "${catalog_report}" "${header}" "${link_record}"
                "${product_header}" "${product_budget_report}")

    if(ARG_TARGET)
        add_dependencies(${ARG_TARGET} ${bundle_target})
        target_include_directories(${ARG_TARGET} PRIVATE "${gen}" "${gen}/scene0")
    endif()
    if(ARG_EMBED)
        set(embed_input "${used}")
        if(ARG_COMPRESS)
            if(ARG_MATERIALIZE)
                message(FATAL_ERROR
                    "mosaico_gsp_add_bundle: COMPRESS cannot be combined with MATERIALIZE")
            endif()
            set(compressed "${out}/${ARG_SYMBOL}.app.gspz")
            add_custom_command(
                OUTPUT "${compressed}"
                COMMAND "${ARG_PYTHON}" "${root}/tools/mosaico_compress_gsp_bundle.py"
                        "${used}" "${compressed}"
                DEPENDS "${used}" "${root}/tools/mosaico_compress_gsp_bundle.py"
                COMMENT "Compressing embedded GSP bundle ${ARG_SYMBOL}"
                VERBATIM)
            set(embed_input "${compressed}")
        endif()
        set(GSP_BUNDLE_SYMBOL "${ARG_SYMBOL}")
        set(GSP_BUNDLE_PATH "${embed_input}")
        set(embed "${out}/${ARG_SYMBOL}_embed.S")
        configure_file("${gsp_dir}/cmake/gsp_embed.S.in" "${embed}" @ONLY)
        set_property(SOURCE "${embed}" APPEND PROPERTY OBJECT_DEPENDS "${embed_input}")
        target_sources(${ARG_TARGET} PRIVATE "${embed}")
    endif()

    set(${ARG_SYMBOL}_BUNDLE "${used}" PARENT_SCOPE)
    set(${ARG_SYMBOL}_FONT_CATALOG "${catalog}" PARENT_SCOPE)
    set(${ARG_SYMBOL}_FONT_CATALOG_REPORT "${catalog_report}" PARENT_SCOPE)
    set(${ARG_SYMBOL}_GEN_DIR "${gen}" PARENT_SCOPE)
    set(${ARG_SYMBOL}_LINK_RECORD "${link_record}" PARENT_SCOPE)
    set(${ARG_SYMBOL}_PRODUCT_HEADER "${product_header}" PARENT_SCOPE)
    set(${ARG_SYMBOL}_PRODUCT_BUDGET_REPORT "${product_budget_report}" PARENT_SCOPE)
    set(${ARG_SYMBOL}_BUNDLE_TARGET "${bundle_target}" PARENT_SCOPE)
endfunction()
