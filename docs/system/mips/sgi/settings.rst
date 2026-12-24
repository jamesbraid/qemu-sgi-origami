.. SPDX-License-Identifier: BSD-3-Clause

.. This page is generated from hw/mips/sgi/sgi-machines.json by
   scripts/sgi_model/settings_doc.py. Edit the generator, not this
   page.

.. _sgi-settings:

Machine settings
================

A launch gives a machine input as ``NAME[.KEY]=VALUE``. Each
product's tables list the settings its offerings take: the kind of
value, the keys of a slotted setting, the QEMU property the value
sets, and the default, with the mark of how well the default is
known (see `Where the defaults come from`_). A setting with no
default and no mark is optional; one marked required must be
given. Where an offering of
the product offers a setting under other keys (the Origin 300's
chassis count, say), the keys shown are the product's first
offering's.

``altix3000``
-------------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``io9-ethernet-first``
     - boolean
     - none
     - -M ``io9-ethernet-first``
     - ``off`` (inferred)

``altix330``
------------

``altix330`` takes no settings.

``altix350``
------------

``altix350`` takes no settings.

``fuel``
--------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``board-id-word``
     - integer
     - none
     - -M ``board-id-word``
     - ``16388`` (approximated)
   * - ``bedrock-revision``
     - integer
     - none
     - -M ``bedrock-revision``
     - none
   * - ``l1-type-code``
     - integer
     - none
     - -M ``l1-type-code``
     - none
   * - ``l1-revision``
     - text
     - none
     - -M ``l1-revision``
     - none
   * - ``ioc3-subsystem-id``
     - integer
     - none
     - -M ``ioc3-subsystem-id``
     - none
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0xf23`` (inferred)
   * - ``chassis-eeprom``
     - file
     - board: 0
     - -M ``chassis-eeprom``
     - none
   * - ``board-eeprom``
     - file
     - board: 0
     - -M ``board-eeprom``
     - none
   * - ``fuel-mac-eeprom``
     - file
     - none
     - -M ``fuel-mac-eeprom``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

Group ``fuel-node-records``: all-or-none of ``chassis-eeprom``, ``board-eeprom``.

``indigo``
----------

The boards of ``indigo`` take different settings, and ``-cpu`` picks the board. A setting another board lists is refused on this one, with a message that names the board.

With ``-cpu R4000`` (topology ``indigo-ip20``), ``indigo`` takes no settings.

With ``-cpu R3000A`` (topology ``indigo-ip12``):

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``aud1``
     - boolean
     - none
     - -M ``aud1``
     - ``off`` (approximated)

``magnum``
----------

``magnum`` takes no settings.

``o2``
------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``password-clear-input``
     - enum (0, 1)
     - none
     - -M ``password-clear-input``
     - ``0`` (approximated)
   * - ``rom-at29c040a-protection``
     - enum (disabled, enabled)
     - none
     - -M ``rom-at29c040a-protection``
     - ``disabled`` (approximated)
   * - ``rom-at29c040a-lower-lock``
     - enum (unlocked, locked)
     - none
     - -M ``rom-at29c040a-lower-lock``
     - ``unlocked`` (approximated)
   * - ``rom-at29c040a-upper-lock``
     - enum (unlocked, locked)
     - none
     - -M ``rom-at29c040a-upper-lock``
     - ``unlocked`` (approximated)
   * - ``identity-eprom-file``
     - file
     - none
     - -M ``identity-eprom-file``
     - none
   * - ``big-endian``
     - boolean
     - none
     - -global ``mips64-cpu.big-endian``
     - none
   * - ``timer-cpu-time``
     - boolean
     - none
     - -M ``timer-cpu-time``
     - ``off`` (approximated)
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``o2plus``
----------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``password-clear-input``
     - enum (0, 1)
     - none
     - -M ``password-clear-input``
     - ``0`` (approximated)
   * - ``rom-at29c040a-protection``
     - enum (disabled, enabled)
     - none
     - -M ``rom-at29c040a-protection``
     - ``disabled`` (approximated)
   * - ``rom-at29c040a-lower-lock``
     - enum (unlocked, locked)
     - none
     - -M ``rom-at29c040a-lower-lock``
     - ``unlocked`` (approximated)
   * - ``rom-at29c040a-upper-lock``
     - enum (unlocked, locked)
     - none
     - -M ``rom-at29c040a-upper-lock``
     - ``unlocked`` (approximated)
   * - ``identity-eprom-file``
     - file
     - none
     - -M ``identity-eprom-file``
     - none
   * - ``timer-cpu-time``
     - boolean
     - none
     - -M ``timer-cpu-time``
     - ``off`` (approximated)
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``octane``
----------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``flash-select``
     - boolean
     - none
     - -M ``flash-select``
     - ``off`` (approximated)
   * - ``flash-strap``
     - boolean
     - none
     - -M ``flash-strap``
     - ``off`` (approximated)
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0x927`` (inferred)
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``octane2``
-----------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``flash-select``
     - boolean
     - none
     - -M ``flash-select``
     - ``on`` (approximated)
   * - ``flash-strap``
     - boolean
     - none
     - -M ``flash-strap``
     - ``on`` (approximated)
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0xe35`` (inferred)
   * - ``fpu-id``
     - integer
     - none
     - -cpu ``fpu-id``
     - ``0x900`` (inferred)
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``onyx2``
---------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0x926`` (inferred)
   * - ``dip-switches``
     - integer
     - none
     - -M ``elsc-dip-switches``
     - none
   * - ``pixel-depth``
     - enum (small, medium)
     - none
     - -global ``sgi-kona.pixel-depth``
     - none
   * - ``display``
     - enum (dg5-2, dg5-8, dg5-2-gvo)
     - none
     - -global ``sgi-kona.display``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``onyx350``
-----------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``board-id-word``
     - integer
     - none
     - -M ``board-id-word``
     - ``8193`` (approximated)
   * - ``bedrock-revision``
     - integer
     - none
     - -M ``bedrock-revision``
     - none
   * - ``l1-type-code``
     - integer
     - none
     - -M ``l1-type-code``
     - none
   * - ``l1-revision``
     - text
     - none
     - -M ``l1-revision``
     - none
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - none
   * - ``chassis-eeprom``
     - file
     - board: 0
     - -M ``chassis-eeprom``
     - none
   * - ``board-eeprom``
     - file
     - board: 0
     - -M ``board-eeprom``
     - none
   * - ``pixel-depth``
     - enum (small, medium)
     - none
     - -global ``sgi-kona.pixel-depth``
     - none
   * - ``display``
     - enum (dg5-2, dg5-8, dg5-2-gvo)
     - none
     - -global ``sgi-kona.display``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``onyx4``
---------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``board-id-word``
     - integer
     - none
     - -M ``board-id-word``
     - ``8193`` (approximated)
   * - ``bedrock-revision``
     - integer
     - none
     - -M ``bedrock-revision``
     - none
   * - ``l1-type-code``
     - integer
     - none
     - -M ``l1-type-code``
     - none
   * - ``l1-revision``
     - text
     - none
     - -M ``l1-revision``
     - none
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - none
   * - ``chassis-eeprom``
     - file
     - board: 0
     - -M ``chassis-eeprom``
     - none
   * - ``board-eeprom``
     - file
     - board: 0
     - -M ``board-eeprom``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``origin200``
-------------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0x926`` (inferred)
   * - ``dip-switches``
     - integer
     - none
     - -M ``elsc-dip-switches``
     - none
   * - ``junk-uart``
     - boolean
     - none
     - -M ``junk-uart``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``origin2000``
--------------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0x926`` (inferred)
   * - ``dip-switches``
     - integer
     - none
     - -M ``elsc-dip-switches``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``origin300``
-------------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``board-id-word``
     - integer
     - none
     - -M ``board-id-word``
     - ``32769`` (approximated)
   * - ``bedrock-revision``
     - integer
     - none
     - -M ``bedrock-revision``
     - none
   * - ``l1-type-code``
     - integer
     - none
     - -M ``l1-type-code``
     - none
   * - ``l1-revision``
     - text
     - none
     - -M ``l1-revision``
     - none
   * - ``ioc3-subsystem-id``
     - integer
     - none
     - -M ``ioc3-subsystem-id``
     - none
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0xf24`` (inferred)
   * - ``chassis-eeprom``
     - file
     - board: 0, 1, 2, ... 7
     - -M ``chassis-eeprom``
     - none
   * - ``board-eeprom``
     - file
     - board: 0, 1, 2, ... 7
     - -M ``board-eeprom``
     - none
   * - ``spd-eeprom``
     - file
     - dimm: 0, 1, 2, 3
     - -M ``spd-eeprom``
     - none
   * - ``brick-serial``
     - text
     - none
     - -global ``sgi-l1.brick-serial``
     - none
   * - ``debug-switches``
     - integer
     - none
     - -global ``sgi-l1.debug-switches``
     - ``0`` (approximated)
   * - ``origin300-l1cmd-compat``
     - boolean
     - none
     - -M ``origin300-l1cmd-compat``
     - ``off`` (approximated)
   * - ``controller-brick-serial``
     - text
     - controller: 0
     - -M ``controller-brick-serial``
     - none
   * - ``controller-board-eeprom``
     - file
     - controller-component: 0/0, 0/1, 0/2, 0/3
     - -M ``controller-board-eeprom``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``origin3000``
--------------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``board-id-word``
     - integer
     - none
     - -M ``board-id-word``
     - ``2`` (approximated)
   * - ``bedrock-revision``
     - integer
     - none
     - -M ``bedrock-revision``
     - none
   * - ``l1-type-code``
     - integer
     - none
     - -M ``l1-type-code``
     - none
   * - ``l1-revision``
     - text
     - none
     - -M ``l1-revision``
     - none
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0xe35`` (inferred)
   * - ``fpu-id``
     - integer
     - none
     - -cpu ``fpu-id``
     - ``0x935`` (inferred)
   * - ``poll-sleep``
     - boolean
     - none
     - -M ``poll-sleep``
     - ``off`` (approximated)
   * - ``l2-controller``
     - boolean
     - none
     - the serial lines that name it
     - ``off`` (approximated)
   * - ``l1-controller``
     - enum (behavioural, firmware)
     - none
     - the serial lines that name it
     - ``behavioural`` (approximated)
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

The ``l1-controller`` setting is offered by the topologies ``onyx3000``, ``origin3200``, ``origin3200-two-ibricks``, ``origin3200-with-ixbrick``, ``origin3200-with-pbrick``, ``origin3200-with-pxbrick``, ``origin3200-xbrick`` default ``behavioural`` (approximated). The product's other topologies do not offer it.

The ``l2-controller`` setting is offered by the topologies ``onyx3000``, ``origin3200``, ``origin3200-two-ibricks``, ``origin3200-with-ixbrick``, ``origin3200-with-pbrick``, ``origin3200-with-pxbrick``, ``origin3200-xbrick``, ``origin3800-128p``, ``origin3800-256p``, ``origin3800-288p``, ``origin3800-320p``, ``origin3800-352p``, ``origin3800-384p``, ``origin3800-416p``, ``origin3800-448p``, ``origin3800-480p``, ``origin3800-512p``, ``origin3800-64p``, ``origin3800-high-bandwidth`` default ``off`` (approximated); ``onyx3400-ir``, ``origin3400``, ``origin3400-two-partitions``, ``origin3400-two-routers``, ``origin3800`` default ``on`` (approximated). The product's other topologies do not offer it.

``origin350``
-------------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``board-id-word``
     - integer
     - none
     - -M ``board-id-word``
     - ``8193`` (approximated)
   * - ``bedrock-revision``
     - integer
     - none
     - -M ``bedrock-revision``
     - none
   * - ``l1-type-code``
     - integer
     - none
     - -M ``l1-type-code``
     - none
   * - ``l1-revision``
     - text
     - none
     - -M ``l1-revision``
     - none
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0xf41`` (inferred)
   * - ``chassis-eeprom``
     - file
     - board: 0
     - -M ``chassis-eeprom``
     - none
   * - ``board-eeprom``
     - file
     - board: 0
     - -M ``board-eeprom``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

``prism``
---------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``l1-type-code``
     - integer (94, 98, 108)
     - board: 1
     - -M ``l1-type-code``
     - required

``tezro``
---------

.. list-table::
   :header-rows: 1

   * - Setting
     - Kind
     - Slots
     - Applied as
     - Default
   * - ``board-id-word``
     - integer
     - none
     - -M ``board-id-word``
     - ``8193`` (approximated)
   * - ``bedrock-revision``
     - integer
     - none
     - -M ``bedrock-revision``
     - none
   * - ``l1-type-code``
     - integer
     - none
     - -M ``l1-type-code``
     - none
   * - ``l1-revision``
     - text
     - none
     - -M ``l1-revision``
     - none
   * - ``prid``
     - integer
     - none
     - -cpu ``prid``
     - ``0xf41`` (inferred)
   * - ``chassis-eeprom``
     - file
     - board: 0
     - -M ``chassis-eeprom``
     - none
   * - ``board-eeprom``
     - file
     - board: 0
     - -M ``board-eeprom``
     - none
   * - ``idle-detect``
     - boolean
     - none
     - -M ``idle-detect``
     - ``off`` (approximated)

Where the defaults come from
----------------------------

Every default carries the mark the manual gives the fact:
``established``, ``inferred`` or ``approximated``. The generator
refuses a default whose basis is not written down, so a launch
tool never shows a value with nothing behind it.

.. list-table::
   :header-rows: 1

   * - Setting
     - Marks
     - Where the value is read from
   * - ``aud1``
     - approximated
     - The machine property's own default, off: the HAL1 gate array, revision 3. An approximation: which board revision gives 3 or 10 is unknown, and the model picks 3, which more of the counted post snippets print (hardware/hal1.rst). Software cannot tell the two apart.
   * - ``board-id-word``
     - approximated, inferred
     - The topology's :term:`Bedrock` record in the model file, or for an Origin 3000 offering the board-id-word of the processor option it selects. The C-brick words are marked in hardware/bricks.rst; the other products' in the board identity inputs of ip35.rst and ip53.rst, whose product-code bits are a software expectation and whose low bits are a model choice.
   * - ``debug-switches``
     - approximated
     - The sgi-l1 device's own default; the stock :term:`PROM`'s read of the word is marked in hardware/l1.rst.
   * - ``flash-select``
     - approximated
     - The Octane board's flash record in the model file, a model choice; see ip30.rst.
   * - ``flash-strap``
     - approximated
     - The Octane board's flash record in the model file, a model choice; see ip30.rst.
   * - ``fpu-id``
     - inferred
     - The processor assembly in the model file, for the FPU revision the product's inventory prints; not a raw read.
   * - ``idle-detect``
     - approximated
     - The machine property's own default, off. An approximation: a woken processor resumes up to one poll period after the store that ends its wait (hardware/r10000.rst).
   * - ``io9-ethernet-first``
     - inferred
     - The machine property's own default, off: SCSI at device 3 and Ethernet at 4, as one Usenet console capture of a 3300 shows. altix3000.rst rates that observed; this table has no observed value, so it shows the nearest one below established.
   * - ``l1-controller``
     - approximated
     - A launch choice, so an approximation: the default is today's behaviour, the model's L1, while a real C-brick runs the firmware, which a launch opts into (hardware/l1.rst).
   * - ``l2-controller``
     - approximated
     - A launch choice, so an approximation either way; the default is off unless the model file authors one. That a rack with an R-brick holds an L2 is established, and the L2 is optional on the Origin 3200 and Onyx 3200 (hardware/l1-l2-link.rst), but starting one rests on model runs, not on those pages. The L2 is the shipped firmware under qemu-ppc behind a model L1 that drops the L2's own requests. A default of on is authored only where the PROM has booted with it; the console output differs from a run without it in timing, NIC ids and the interleaving of one boot line. The topologies are listed in hardware/l1-l2-link.rst, which is written by hand and must change with the model files.
   * - ``origin300-l1cmd-compat``
     - approximated
     - The machine property's own default, off; the commands it enables are an approximation (hardware/l1.rst).
   * - ``password-clear-input``
     - approximated
     - The level the release boot matrix and recent model runs use, 0, so an approximation; IRIX reaches its login at both levels, and whether the O2 fits the input, and its level, is unknown (hardware/mace.rst). Approximated; the owner decided the default 2026-11-29 and set it to 0 on 2026-12-02.
   * - ``poll-sleep``
     - approximated
     - The machine's own default: on from 128 processors, off below. An approximation, since a waiting processor sees a change up to a millisecond late (hardware/bedrock.rst).
   * - ``prid``
     - established, inferred
     - The processor assembly in the model file, for the part revision the product's inventory prints. The Origin 3000's R14000 values are marked in hardware/bricks.rst; no product's raw PRId was read.
   * - ``rm-count``
     - inferred
     - The default pipe's own value in the model file: the one captured Onyx 3000 inventory prints two RM10 boards on each IR3 pipe, a different configuration, and no source gives an Onyx 3400's shipped count (hardware/kona.rst).
   * - ``rom-at29c040a-lower-lock``
     - approximated
     - The state every working O2 boot has used, so an approximation; the board's lock states are unknown (hardware/at29c040a.rst). Approximated, approved by the owner 2026-11-29.
   * - ``rom-at29c040a-protection``
     - approximated
     - The shipped Atmel part has protection off (hardware/at29c040a.rst), but the board's own power-up state is unknown, so an approximation. Approximated, approved by the owner 2026-11-29.
   * - ``rom-at29c040a-upper-lock``
     - approximated
     - The state every working O2 boot has used, so an approximation; the board's lock states are unknown (hardware/at29c040a.rst). Approximated, approved by the owner 2026-11-29.
   * - ``timer-cpu-time``
     - approximated
     - The machine property's own default, off. An approximation: guest time advances only while the vCPU thread runs (hardware/crime.rst).
