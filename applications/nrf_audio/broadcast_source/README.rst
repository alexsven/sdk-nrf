.. _nrf_audio_broadcast_source_app:

.. ncs-sample::
   :title: nRF Audio: Broadcast source

   The nRF Audio broadcast source application implements the :ref:`BIS gateway mode <nrf_audio_app_overview>`.

   In this mode, transmitting broadcast audio happens using Broadcast Isochronous Stream (BIS) and Broadcast Isochronous Group (BIG).
   Play and pause are emulated by enabling and disabling stream, respectively.

   The following limitations apply to this application:

   * One BIG with two BIS streams.
   * Audio input: USB or I2S (Line-in or using Pulse Density Modulation).
   * Configuration: 16-bit, several bit rates ranging from 32 kbps to 124 kbps.

.. _nrf_audio_broadcast_source_app_requirements:

Requirements
************

The application shares the :ref:`requirements common to all nRF Audio application <nrf_audio_app_requirements>`.

.. _nrf_audio_broadcast_source_app_ui:

User interface
**************

Most of the user interface mappings are common across all nRF Audio applications.
See the :ref:`nrf_audio_app_ui` page for detailed overview.

This application uses specific mapping for the following user interface elements:

* Pressed on the broadcast source device during playback:

  * **PLAY/PAUSE** - Starts or pauses the playback of the stream.
  * **BTN 4** -  Toggles between the normal audio stream and different test tones generated on the device.
    Use this tone to check the synchronization of headsets.

* **LED1** - Blinking blue - Device has started broadcasting audio.
* **RGB** - Solid green - The device is programmed as the gateway.

.. _nrf_audio_broadcast_source_app_configuration:

Configuration
*************

The application requires the ``CONFIG_NRF_AUDIO_TRANSPORT_BIS`` Kconfig option to be set to ``y`` in the :ncs-file:`/applications/nrf_audio/prj.conf` file for `Building and running`_ to succeed.

For other configuration options, see :ref:`nrf_audio_app_configuration`.

For information about how to configure applications in the |NCS|, see :ref:`configure_application`.

.. _nrf_audio_broadcast_source_app_building:

Building and running
********************

This application can be found under :file:`applications/nrf_audio/broadcast_source` in the nRF Connect SDK folder structure, but it uses :file:`.conf` files at :file:`applications/nrf_audio/`.

The nRF5340 Audio DK comes preprogrammed with basic firmware that indicates if the kit is functional.
See :ref:`nrf_audio_app_dk_testing_out_of_the_box` for more information.

To build the application, complete the following steps:

1. Select the BIS mode by setting the ``CONFIG_NRF_AUDIO_TRANSPORT_BIS`` Kconfig option to ``y`` in the :ncs-file:`/applications/nrf_audio/prj.conf` file.
#. Complete the steps for building and programming common to all audio applications using one of the following methods:

   * :ref:`nrf_audio_app_building_script`
   * :ref:`nrf_audio_app_building_standard`

After programming, the broadcast source automatically starts broadcasting the default 48-kHz audio stream.

Wi-Fi stereo input
==================

An experimental Wi-Fi input is available for ``nrf7120dk/nrf7120/cpuapp``.
It uses the standard broadcast source and its one subgroup with left and right
BISes. USB and I2S are not used in this build. Build with both configuration
fragments from the workspace root::

   west build --sysbuild -b nrf7120dk/nrf7120/cpuapp nrf/applications/nrf_audio \
     -d build-broadcast-wifi -- \
     -DEXTRA_CONF_FILE="broadcast_source/overlay-broadcast_source.conf;broadcast_source/overlay-wifi.conf" \
     -DEXTRA_DTC_OVERLAY_FILE=broadcast_source/wifi.overlay

Flash the build with ``west flash -d build-broadcast-wifi``.
The Wi-Fi ROM patch is included in the merged image selected by the flash runner.

The Wi-Fi and Bluetooth LE coexistence driver is enabled. Wi-Fi low-power mode
is disabled to avoid delayed or bursty audio delivery. Connect the DK to an
access point with internet access; 5 GHz Wi-Fi is recommended for the first
test.
To save a WPA2-PSK network, enter the following in the DK's RTT shell,
substituting the SSID and passphrase locally::

   wifi cred add -s "<SSID>" -k 1 -p "<passphrase>"
   kernel reboot cold

The add command reports errors; a successful command returns to the shell
prompt. After reboot, the DK automatically connects using the saved credentials
and attempts to reconnect if the connection is lost. Inspect its connection and
DHCP address in the RTT shell::

   wifi status
   net iface

To change the password for the same SSID, repeat the add command with the new
password and reboot. To move to a different SSID, add the new network, then
delete the old one and reboot::

   wifi cred add -s "<NEW_SSID>" -k 1 -p "<new passphrase>"
   wifi cred delete "<OLD_SSID>"
   kernel reboot cold

Two credential slots allow the new network to be added before deleting the old
one. If both slots are already occupied, delete an unwanted network first.
Remove the old entry rather than relying on automatic selection between
multiple saved networks. Check for errors after each command.

Credentials are stored unencrypted in the settings partition and can be
extracted by someone with device/debug access. Shell history is disabled, but
the passphrase is visible when entered, and ``wifi cred list`` displays saved
passwords in plaintext. Do not share RTT transcripts containing credentials.
Deleting an entry does not guarantee secure erasure of old flash records.
DHCP addresses can change; configure a DHCP reservation in the router if a
sender should always use the same address.

Direct NRK radio
----------------

The Wi-Fi overlay enables ``CONFIG_NRF_AUDIO_WIFI_SOURCE_NRK_MP3``. With this
option, the DK fetches the NRK mP3 live radio station directly over HTTP,
follows its current HTTP redirects, decodes the MP3 stream on-device, and feeds
stereo PCM to the standard broadcast source. No PC-side sender is used.

The NRK build uses these nRF7120 DK user buttons (devicetree aliases):

* ``SW0`` (``sw0``): play/pause, enabling or disabling the broadcast as before.
* ``SW2`` (``sw2``): previous station.
* ``SW3`` (``sw3``): next station.

``SW1`` is unused. Test-tone controls are not mapped in this build.
The station list, in order, is NRK P1, P1+, P2, P3, P3 Musikk, mP3,
Nyheter, Radio Super, Klassisk, Sami radio, Jazz, Folkemusikk, and Sport.
These are the national streams listed at https://lyd.nrk.no/; P1 district
variants are not included. Selection wraps at either end and starts at mP3
after reboot. It can also be changed while paused.
The selected name is logged. Station changes discard buffered audio and
reconnect only the radio input, leaving the Auracast broadcast running.
After the announcement, there is silence if the new stream is still connecting
or prefilling.
Rapid presses invalidate earlier selections; the stream thread handles all
network operations and switches to the latest selection after any in-progress
DNS/connect operation or socket read returns (receive timeout: two seconds).
The NRK option enables native socket send/receive timeout support.
If no MP3 audio is decoded for ten seconds, the input socket is closed and the
stream is reopened rather than retrying receive timeouts indefinitely.
If radio progress has stopped for at least 60 seconds despite stream retries,
the stream thread cycles only the Wi-Fi interface so saved-network connection
and DHCP setup can run again. This also handles a stalled data path whose
IPv4 lease still looks valid. Recovery attempts are at least 60 seconds apart,
including during an access-point or internet/server outage.
These actions leave the Auracast broadcast and station selection intact and log
the reason for recovery. Periodic CPU-load logging remains disabled.
Automatic recovery is a safeguard, not a fix for the underlying network stalls
or a guarantee of gap-free playback.

The radio stream thread uses a 48-KiB stack for decoder scratch space and buffers.
Decoded audio is buffered for up to one second, with a 750-ms prefill
before playback or after an underrun, to absorb bursty internet delivery.
The MP3 decoder retains compressed lookahead across TCP reads so partial frames
are not discarded at packet boundaries.
The TCP receive window is 16 KiB, backed by an enlarged packet pool.
Application RAM is limited below the Wi-Fi shared-memory region to prevent
audio buffers from overlapping Wi-Fi IPC.
The current high-quality station stream is 48 kHz; other sample rates or an
unsupported redirect scheme are reported and retried. The audio is fetched
over plain HTTP, so the stream is not encrypted in transit.

NRK describes its live streams as intended for private use and says other uses
to create new services require its approval. Keep this experiment to private
listening and do not redistribute the stream.

Spoken station names
^^^^^^^^^^^^^^^^^^^

The NRK build announces the selected station in Norwegian Bokmal before
playing its radio audio, including on startup or resume.
These are synthetic eSpeak NG ``nb`` voice clips, generated offline rather than
recordings of NRK presenters or jingles. No TTS engine, PC, or speech service
is used during playback.
Rapid station changes interrupt the previous announcement and start the latest
one. Station changes while paused are announced when playback resumes.
Network reconnections alone do not repeat announcements.

``src/modules/nrk_prompts/stations.lc3.bin`` contains 13 concatenated raw
LC3 clips (299640 bytes), indexed by the generated
``nrk_station_prompts.h``. Each mono frame is 120 bytes: standard LC3,
48 kHz, 10 ms, 96 kbps. Frames are duplicated to the left and right BISes.
They pass through the existing audio queue and encoder thread without being
decoded or re-encoded. The asset remains read-only in flash; only the current
stereo frame is copied into an existing audio buffer.
The fixed codec format is checked at build time and at the encoder bypass.
The radio input connects and buffers while the announcement plays.

The normal firmware build uses the checked-in assets and does not require
speech or host codec tools. To regenerate them from the workspace root,
install eSpeak NG on the host and build the SDK's liblc3 host tools::

   make -C modules/lib/liblc3 BUILD_DIR=/tmp/nrk-lc3-build \
     BIN_DIR=/tmp/nrk-lc3-bin elc3 dlc3
   LD_LIBRARY_PATH=/tmp/nrk-lc3-bin \
     python3 nrf/applications/nrf_audio/src/modules/nrk_prompts/generate.py \
     --encoder /tmp/nrk-lc3-bin/elc3 --decoder /tmp/nrk-lc3-bin/dlc3 \
     --preview-dir /tmp/nrk-station-previews

The generator synthesizes names locally, resamples to 48 kHz, normalizes peaks
to approximately -6 dBFS, adds silent lead-in/tail padding, encodes the clips,
and validates their framing and decoded PCM.
The optional preview directory contains decoded WAVs for listening, including
``all-stations.wav``. It is not part of the firmware.

CPU characterization
---------------------

The normal Wi-Fi build disables periodic CPU-load logging and omits the thread
analyzer to avoid profiling/logging overhead during playback.

Append ``broadcast_source/overlay-wifi-profile.conf`` to ``EXTRA_CONF_FILE``
when building the Wi-Fi source to enable optional profiling.
The UART log reports CPU load in five-second windows and thread analyzer
snapshots every 30 seconds, including stack high-water usage.

CPU load uses the architecture idle hooks and includes interrupt processing.
Thread runtime counters use the system clock, which continues during sleep;
the analyzer's printed thread percentages are cumulative since boot.
For steady-state per-thread load, subtract successive total-cycle counters
and divide by the sum of the cycle deltas across all threads, including idle.
Interrupt time is attributed to the interrupted thread rather than reported
separately. These measurements cover the application CPU, not the Wi-Fi
firmware cores, and include profiling overhead.
Exclude connection startup and rebuffering windows when characterizing normal
playback. Omit the profiling fragment for the normal build.

PC-to-DK UDP input
------------------

To use the existing Windows loopback sender instead, disable
``CONFIG_NRF_AUDIO_WIFI_SOURCE_NRK_MP3`` in ``overlay-wifi.conf`` and rebuild.
The audio receiver listens on UDP port 5004. The sender and receiver must be
able to exchange traffic on the local network.

On Windows 10/11 with 64-bit Python, install the sender dependency in a virtual
environment from the ``broadcast_source/wifi_sender`` directory::

   py -3 -m venv .venv
   .\.venv\Scripts\python.exe -m pip install -r requirements.txt
   .\.venv\Scripts\python.exe wifi_audio_sender.py --list-devices
   .\.venv\Scripts\python.exe wifi_audio_sender.py --device <index> --host <DK_IPv4_address>

Choose the loopback device corresponding to the Windows playback endpoint used
by the application. The sender captures the endpoint's shared audio mix, so
other applications and system sounds on the same endpoint are included.
It requests stereo, 48-kHz, 16-bit input; set the endpoint to a compatible
format if opening the stream fails. Press Ctrl+C to stop the sender. The
broadcaster outputs silence while no audio is available. UDP has no connection
confirmation; sender output does not establish that the DK received data.

The protocol sends a versioned header, session identifier and sequence number
followed by 5 ms of interleaved stereo PCM in each datagram. The DK buffers
audio, conceals short packet gaps with silence, rejects late packets, and uses
small sample-rate corrections to limit clock drift. Longer gaps and buffer
overruns cause rebuffering. Logs report these events and missed deadlines.

Use only a trusted network: UDP audio is not authenticated or encrypted by the
application, and other network clients can inject or intercept it. The default
Auracast broadcast is also unencrypted. Use audio you are entitled to broadcast;
WASAPI cannot capture protected content when the platform prevents it.
This input, its coexistence behavior and the Windows sender have been tested
on target hardware but require further validation; a successful build does
not prove glitch-free playback.

.. _nrf_audio_broadcast_source_app_testing:

Testing
*******

.. note::
    |nrf_audio_external_devices_note|

To test the broadcast source application, complete the following steps:

1. Make sure you have another nRF5340 Audio DK for testing purposes.
#. Program the other DK with the :ref:`broadcast sink <nrf_audio_broadcast_sink_app>` application.
   The broadcast sink device automatically synchronizes with the broadcast source after programming.
#. Proceed to testing the broadcast source using the :ref:`nrf_audio_broadcast_source_app_ui` buttons and LEDs.

Dependencies
************

For the list of dependencies, check the application's source files.
