set(WINDOWS_INSTALL_FILES "veyon-${VEYON_WINDOWS_ARCH}-${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}.${VERSION_BUILD}")

set(DLLDIR "${MINGW_PREFIX}/bin")
set(DLLDIR_LIB "${MINGW_PREFIX}/lib")
string(REGEX MATCH "^[^.]+" GCC_VERSION_MAJOR ${CMAKE_CXX_COMPILER_VERSION})
set(DLLDIR_GCC "/usr/lib/gcc/${MINGW_TARGET}/${GCC_VERSION_MAJOR}-posix")
set(QT_PLUGIN_DIR "${MINGW_PREFIX}/plugins")
set(QCA_CRYPTO_PLUGIN "${DLLDIR_LIB}/qca-qt6/crypto/libqca-ossl.dll")
set(JPEG_DLL "libjpeg-62.dll")
set(WINDOWS_TEXT_CONVERTER todos)

if("$ENV{MSYSTEM}" STREQUAL "UCRT64")
	set(DLLDIR_LIB "${MINGW_PREFIX}/bin")
	set(DLLDIR_GCC "${MINGW_PREFIX}/bin")
	set(QT_PLUGIN_DIR "${MINGW_PREFIX}/share/qt6/plugins")
	set(QCA_CRYPTO_PLUGIN "${QT_PLUGIN_DIR}/crypto/libqca-ossl.dll")
	set(JPEG_DLL "libjpeg-8.dll")
	set(WINDOWS_TEXT_CONVERTER unix2dos)
endif()

if(VEYON_BUILD_WIN64)
	set(DLL_GCC "libgcc_s_seh-1.dll")
	set(DLL_DDENGINE "ddengine64.dll")
else()
	set(DLL_GCC "libgcc_s_dw2-1.dll")
	set(DLL_DDENGINE "ddengine.dll")
endif()

function(find_installer_file output_var)
	foreach(candidate IN LISTS ARGN)
		if(EXISTS "${candidate}")
			set(${output_var} "${candidate}" PARENT_SCOPE)
			return()
		endif()
	endforeach()
	message(FATAL_ERROR "Could not find installer dependency ${output_var}; checked: ${ARGN}")
endfunction()

find_installer_file(DLL_JPEG "${DLLDIR}/${JPEG_DLL}" "${DLLDIR}/libjpeg-62.dll")
find_installer_file(DLL_PNG "${DLLDIR}/libpng16-16.dll")
find_installer_file(DLL_QCA "${DLLDIR}/libqca-qt6.dll")
find_installer_file(DLL_SASL "${DLLDIR}/libsasl2-3.dll")
find_installer_file(DLL_LDAP "${DLLDIR}/libldap.dll" "${DLLDIR}/libldap-2.dll")
find_installer_file(DLL_LBER "${DLLDIR}/liblber.dll" "${DLLDIR}/liblber-2.dll")
find_installer_file(DLL_INTERCEPTION "${DLLDIR}/interception.dll")
find_installer_file(DLL_LZO "${DLLDIR}/liblzo2-2.dll")
find_installer_file(DLL_ZLIB "${DLLDIR_LIB}/zlib1.dll" "${DLLDIR}/zlib1.dll")
find_installer_file(DLL_WINPTHREAD "${DLLDIR_LIB}/libwinpthread-1.dll" "${DLLDIR}/libwinpthread-1.dll")
find_installer_file(DLL_STDCXX "${DLLDIR_GCC}/libstdc++-6.dll" "${DLLDIR}/libstdc++-6.dll")
find_installer_file(DLL_GCC_RUNTIME "${DLLDIR_GCC}/${DLL_GCC}" "${DLLDIR}/${DLL_GCC}")
find_installer_file(QCA_PLUGIN "${QCA_CRYPTO_PLUGIN}")
find_installer_file(QT_IMAGE_PLUGIN "${QT_PLUGIN_DIR}/imageformats/qjpeg.dll")
find_installer_file(QT_PLATFORM_PLUGIN "${QT_PLUGIN_DIR}/platforms/qwindows.dll")
find_installer_file(QT_TLS_PLUGIN "${QT_PLUGIN_DIR}/tls/qopensslbackend.dll")

file(GLOB GCC_SSP_DLLS
	"${MINGW_PREFIX}/lib/gcc/*/*/libssp-0.dll"
	"${MINGW_PREFIX}/lib/gcc/*/*/*/libssp-0.dll")
if(GCC_SSP_DLLS)
	list(GET GCC_SSP_DLLS 0 DLL_SSP)
elseif(NOT "$ENV{MSYSTEM}" STREQUAL "UCRT64")
	find_installer_file(DLL_SSP "${DLLDIR_GCC}/libssp-0.dll" "${DLLDIR}/libssp-0.dll")
endif()

file(GLOB OPENSSL_DLLS "${DLLDIR}/libcrypto-*.dll" "${DLLDIR}/libssl-*.dll")
if(NOT OPENSSL_DLLS)
	message(FATAL_ERROR "Could not find the OpenSSL runtime DLLs in ${DLLDIR}")
endif()

file(GLOB QT_STYLE_PLUGINS "${QT_PLUGIN_DIR}/styles/*.dll")
if(QT_STYLE_PLUGINS)
	set(QT_STYLE_INSTALL_COMMANDS COMMAND cp ${QT_STYLE_PLUGINS} ${WINDOWS_INSTALL_FILES}/styles)
endif()
if(DLL_SSP)
	set(DLL_SSP_INSTALL_COMMAND COMMAND cp ${DLL_SSP} ${WINDOWS_INSTALL_FILES})
endif()

if(WITH_BUNDLED_LIBVNC)
	# the bundled LibVNCServer/LibVNCClient are linked statically; the TurboJPEG library is needed if it
	# was found instead of using LibVNCServer's TurboJPEG shim on top of libjpeg
	if(TURBOJPEG_LIBRARY)
		set(LIBVNC_INSTALL_COMMANDS COMMAND cp ${DLLDIR}/libturbojpeg.dll ${WINDOWS_INSTALL_FILES})
	endif()
else()
	set(LIBVNC_INSTALL_COMMANDS
		COMMAND cp ${DLLDIR}/libvncclient.dll ${WINDOWS_INSTALL_FILES}
		COMMAND cp ${DLLDIR}/libvncserver.dll ${WINDOWS_INSTALL_FILES})
endif()

add_custom_target(windows-binaries
	COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --config $<CONFIGURATION>
	COMMAND rm -rf ${WINDOWS_INSTALL_FILES}*
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/interception
	COMMAND cp ${CMAKE_SOURCE_DIR}/3rdparty/interception/* ${WINDOWS_INSTALL_FILES}/interception
	COMMAND cp ${CMAKE_SOURCE_DIR}/3rdparty/ddengine/${DLL_DDENGINE} ${WINDOWS_INSTALL_FILES}
	COMMAND cp core/veyon-core.dll ${WINDOWS_INSTALL_FILES}
	COMMAND find . -mindepth 2 -name 'veyon-*.exe' -exec cp '{}' ${WINDOWS_INSTALL_FILES}/ '\;'
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/plugins
	COMMAND find plugins/ -name '*.dll' -exec cp '{}' ${WINDOWS_INSTALL_FILES}/plugins/ '\;'
	COMMAND mv ${WINDOWS_INSTALL_FILES}/plugins/lib*.dll ${WINDOWS_INSTALL_FILES}
	COMMAND mv ${WINDOWS_INSTALL_FILES}/plugins/vnchooks.dll ${WINDOWS_INSTALL_FILES}
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/translations
	COMMAND cp translations/*qm ${WINDOWS_INSTALL_FILES}/translations/
	COMMAND cp ${DLL_JPEG} ${DLL_PNG} ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${OPENSSL_DLLS} ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${DLL_QCA} ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${DLL_SASL} ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${DLL_LDAP} ${DLL_LBER} ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${DLL_INTERCEPTION} ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${DLL_LZO} ${WINDOWS_INSTALL_FILES}
	${LIBVNC_INSTALL_COMMANDS}
	COMMAND cp ${DLL_ZLIB} ${DLL_WINPTHREAD} ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${DLL_STDCXX} ${DLL_GCC_RUNTIME} ${WINDOWS_INSTALL_FILES}
	${DLL_SSP_INSTALL_COMMAND}
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/crypto
	COMMAND cp ${QCA_PLUGIN} ${WINDOWS_INSTALL_FILES}/crypto
	COMMAND cp ${DLLDIR}/Qt6Core.dll
				${DLLDIR}/Qt6Core5Compat.dll
				${DLLDIR}/Qt6Gui.dll
				${DLLDIR}/Qt6Widgets.dll
				${DLLDIR}/Qt6Network.dll
				${DLLDIR}/Qt6Concurrent.dll
				${DLLDIR}/Qt6HttpServer.dll
				${DLLDIR}/Qt6WebSockets.dll
			${WINDOWS_INSTALL_FILES}
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/imageformats
	COMMAND cp ${QT_IMAGE_PLUGIN} ${WINDOWS_INSTALL_FILES}/imageformats
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/platforms
	COMMAND cp ${QT_PLATFORM_PLUGIN} ${WINDOWS_INSTALL_FILES}/platforms
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/styles
	${QT_STYLE_INSTALL_COMMANDS}
	COMMAND mkdir -p ${WINDOWS_INSTALL_FILES}/tls
	COMMAND cp ${QT_TLS_PLUGIN} ${WINDOWS_INSTALL_FILES}/tls
	COMMAND ${MINGW_TOOL_PREFIX}strip ${WINDOWS_INSTALL_FILES}/*.dll ${WINDOWS_INSTALL_FILES}/*.exe ${WINDOWS_INSTALL_FILES}/plugins/*.dll ${WINDOWS_INSTALL_FILES}/platforms/*.dll ${WINDOWS_INSTALL_FILES}/styles/*.dll ${WINDOWS_INSTALL_FILES}/crypto/*.dll
	COMMAND cp ${CMAKE_SOURCE_DIR}/COPYING ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${CMAKE_SOURCE_DIR}/COPYING ${WINDOWS_INSTALL_FILES}/LICENSE.TXT
	COMMAND cp ${CMAKE_SOURCE_DIR}/README.md ${WINDOWS_INSTALL_FILES}/README.TXT
	COMMAND ${WINDOWS_TEXT_CONVERTER} ${WINDOWS_INSTALL_FILES}/*.TXT
	COMMAND cp -ra ${CMAKE_SOURCE_DIR}/nsis ${WINDOWS_INSTALL_FILES}
	COMMAND cp ${CMAKE_BINARY_DIR}/nsis/veyon.nsi ${WINDOWS_INSTALL_FILES}
	COMMAND find ${WINDOWS_INSTALL_FILES} -ls
)

add_custom_target(create-windows-installer
	COMMAND makensis ${WINDOWS_INSTALL_FILES}/veyon.nsi
	COMMAND mv ${WINDOWS_INSTALL_FILES}/veyon-*setup.exe .
	COMMAND rm -rf ${WINDOWS_INSTALL_FILES}
	DEPENDS windows-binaries
)

add_custom_target(prepare-dev-nsi
	COMMAND sed -i ${WINDOWS_INSTALL_FILES}/veyon.nsi -e "s,/SOLID lzma,zlib,g"
	DEPENDS windows-binaries)

add_custom_target(dev-nsi
	DEPENDS prepare-dev-nsi create-windows-installer
)

