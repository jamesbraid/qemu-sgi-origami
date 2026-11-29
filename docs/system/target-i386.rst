.. _QEMU-PC-System-emulator:

x86 System emulator
-------------------

Board-specific documentation
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

..
   This table of contents should be kept sorted alphabetically
   by the title text of each file, which isn't the same ordering
   as an alphabetical sort by filename.

.. toctree::
   :maxdepth: 1

   i386/pc
   i386/microvm
   i386/nitro-enclave
   i386/sgi/io-trace
   i386/sgi/analog-video
   i386/sgi/arsenic
   i386/sgi/cobalt
   i386/sgi/da1100
   i386/sgi/ieee1394
   i386/sgi/lithium
   i386/sgi/ns-pc87307
   i386/sgi/piix4
   i386/sgi/qlogic-isp1080
   i386/sgi/rendering-engine
   i386/sgi/video-io
   i386/sgi/visual-workstation

Architectural features
~~~~~~~~~~~~~~~~~~~~~~

.. toctree::
   :maxdepth: 1

   i386/cpu
   i386/hyperv
   i386/xen
   i386/xenpvh
   i386/kvm-pv
   i386/sgx
   i386/amd-memory-encryption
   i386/tdx

OS requirements
~~~~~~~~~~~~~~~

On x86_64 hosts, the default set of CPU features enabled by the KVM
accelerator require the host to be running Linux v4.5 or newer.
