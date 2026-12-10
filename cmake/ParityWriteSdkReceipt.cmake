# Called by the SDK install after its files have been copied into the prefix.
set(_parity_prefix "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")
string(TOLOWER "${CMAKE_INSTALL_CONFIG_NAME}" _parity_config)
set(_parity_receipt "")
foreach(_parity_artifact IN LISTS _parity_sdk_artifacts)
    file(SHA256 "${_parity_prefix}/${_parity_artifact}" _parity_digest)
    string(APPEND _parity_receipt "${_parity_digest} ${_parity_artifact}\n")
endforeach()
file(WRITE "${_parity_prefix}/${_parity_sdk_package_dir}/ParitySdkReceipt-${_parity_config}.txt"
    "${_parity_receipt}")
