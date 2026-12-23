include(CheckIPOSupported)

check_ipo_supported(RESULT IPO_SUPPORTED OUTPUT IPO_ERROR)

option(PS2X_RELEASE_LTCG "Release: whole-program optimisation (/GL, /LTCG, IPO)" OFF)

function(EnableFastReleaseMode TargetName)
    message("> Enabling optimization for: ${TargetName}")
    if(MSVC)
        target_compile_options(${TargetName} PRIVATE
            $<$<CONFIG:Release>:
                /O2 # speed
                /Ob2 # inline aggressively
                /Oi # intrinsics
                /Gy # function-level linking
                /Gw # global data in COMDAT
                /GF # string pooling
                /Zc:inline # remove unreferenced inline
                /fp:fast # fast math (graphics friendly)
                /DNDEBUG
                /arch:AVX2 # Advanced Vector Extensions 2
                /GS- # Disable Buffer Security Check (faster)
                /Qspectre- # Disable Spectre mitigations (faster)
            >
        )

        if(TARGET ${TargetName})
            target_link_options(${TargetName} PRIVATE
                $<$<CONFIG:Release>:
                    /OPT:REF # remove unreferenced
                    /OPT:ICF # fold identical COMDATs
                >
            )
        endif()

        if(PS2X_RELEASE_LTCG)
            target_compile_options(${TargetName} PRIVATE $<$<CONFIG:Release>:/GL>)
            if(TARGET ${TargetName})
                target_link_options(${TargetName} PRIVATE $<$<CONFIG:Release>:/LTCG>)
            endif()
        endif()
    endif()

    if(PS2X_RELEASE_LTCG AND IPO_SUPPORTED)
        set_property(TARGET ${TargetName} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    elseif(PS2X_RELEASE_LTCG)
        message(WARNING "Interprocedural optimization not supported: ${ipo_error}")
    endif()
endfunction()