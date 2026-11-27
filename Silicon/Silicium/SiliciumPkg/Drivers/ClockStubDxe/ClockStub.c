/*
 * Copyright (c) 2026, rmx2202-woa contributors.
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * A no-op EFI_CLOCK_PROTOCOL provider for the realme GT (RMX2202).
 *
 * Why this exists
 * ---------------
 * The stock OPPO ClockDxe hangs on this device (see docs/CLOCKDXE-FINDINGS.md
 * in the rmx2202-woa tree): Clock_InitTarget performs the only raw MMIO writes
 * in the init path, into GPUCC/CAMCC/VIDEOCC blocks whose power domain is off
 * under the BootShim. A store into a gated clock block never completes on the
 * AXI bus, so the core stalls forever inside the store -- no ASSERT, no log,
 * no dump. The two byte-level patches tried against it (v92 "dcd" and v112
 * "skip_dcd_block") both aimed at calls that run after those stores, so neither
 * could prevent the hang.
 *
 * Every driver that consumes EFI_CLOCK_PROTOCOL on this board does so only to
 * *vote* for clocks that the phone's own XBL has already left enabled at the
 * rates its splash pipeline needs (XBL runs its own full ClockDxe before
 * handing off). Auditing the binary against the prebuilt stack:
 *
 *   DisplayDxe  GetClockID, EnableClock, SetClockFreqHz (HZ_CLOSEST),
 *               SelectExternalSource, GetClockPowerDomainID,
 *               EnableClockPowerDomain, SetClockDivider, GetClockDividerID
 *   UFSDxe      GetClockID, EnableClock, IsClockEnabled, SetClockFreqHz,
 *               DisableClock
 *   UsbConfigDxe, CPRDxe, EnvDxe, QcomBds: query/vote members only
 *   I2CDxe      never calls it, but its depex hard-depends on the protocol
 *               being present, so it never dispatched at all since ClockDxe
 *               left the build (v68).
 *
 * This stub publishes the protocol with the v9 layout and answers every call
 * without touching hardware: enables and votes succeed as no-ops, the IS_ON /
 * IS_ENABLED queries report TRUE (which matches the hardware state XBL left),
 * and ID lookups hand out stable per-name handles so callers never see an
 * error path they were not written to survive.
 */

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/EFIClock.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>

STATIC VOID ClockStubFlushLog (VOID);

/*
 * Clock names are matched to stable non-zero handles so repeated lookups of
 * the same name (DisplayDxe walks its clock lists on every power-on) answer
 * identically. The hash itself is never interpreted by this driver: callers
 * only round-trip it.
 */
STATIC UINTN ClockStubNameId (IN CONST CHAR8 *Name)
{
  UINTN  Hash = 0xCBF29CE484222325ULL;    /* FNV-1a 64 */
  UINTN  Index;

  if (Name == NULL) {
    return 1;
  }

  for (Index = 0; Name[Index] != 0; Index++) {
    Hash ^= (UINTN)(UINT8)Name[Index];
    Hash *= 0x100000001B3ULL;
  }

  /* bit 0 set so no name can map to zero */
  return (UINTN)(Hash | 1);
}

STATIC EFI_STATUS EFIAPI ClockStubGetClockId (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  CONST CHAR8         *ClockName,
  OUT UINTN               *ClockId)
{
  if (ClockId != NULL) {
    *ClockId = ClockStubNameId (ClockName);
    DEBUG ((DEBUG_ERROR, "ClockStub: GetClockId(\"%a\") -> 0x%lx\n", ClockName, (UINT64)*ClockId));
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetId (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  CONST CHAR8         *Name,
  OUT UINTN               *ClockId)
{
  if (ClockId != NULL) {
    *ClockId = ClockStubNameId (Name);
    DEBUG ((DEBUG_ERROR, "ClockStub: GetID(\"%a\") -> 0x%lx\n", Name, (UINT64)*ClockId));
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubEnableClock (
  IN EFI_CLOCK_PROTOCOL  *This,
  IN UINTN               ClockId)
{
  DEBUG ((DEBUG_ERROR, "ClockStub: EnableClock(0x%lx) -> already on (no-op)\n", (UINT64)ClockId));
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubDisableClock (
  IN EFI_CLOCK_PROTOCOL  *This,
  IN UINTN               ClockId)
{
  /*
   * Report success but do not gate anything: XBL left every clock the display,
   * UFS and USB paths use running, and a no-op disable keeps it that way.
   */
  DEBUG ((DEBUG_ERROR, "ClockStub: DisableClock(0x%lx) -> ignored\n", (UINT64)ClockId));
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubIsClockEnabled (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINTN               ClockId,
  OUT BOOLEAN             *IsEnabled)
{
  if (IsEnabled != NULL) {
    *IsEnabled = TRUE;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubIsClockOn (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINTN               ClockId,
  OUT BOOLEAN             *IsOn)
{
  if (IsOn != NULL) {
    *IsOn = TRUE;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubSetClockFreqHz (
  IN  EFI_CLOCK_PROTOCOL         *This,
  IN  UINTN                      ClockId,
  IN  UINT32                     Freq,
  IN  EFI_CLOCK_FREQUENCY_TYPE   Match,
  OUT UINT32                     *ResultFreq)
{
  /*
   * Report the requested frequency without reprogramming anything: the clock
   * keeps the rate XBL chose. DisplayDxe passes the panel XML's clock rates
   * with Match = HZ_CLOSEST and only checks the status code.
   */
  DEBUG ((
    DEBUG_ERROR,
    "ClockStub: SetClockFreqHz(0x%lx, %u Hz, match %u) -> kept at XBL rate (no-op)\n",
    (UINT64)ClockId,
    Freq,
    (UINT32)Match
    ));

  if (ResultFreq != NULL) {
    *ResultFreq = Freq;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetClockFreqHz (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINTN               ClockId,
  OUT UINT32              *FreqHz)
{
  if (FreqHz != NULL) {
    *FreqHz = 0;    /* "could not be determined", per the protocol contract */
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubCalcClockFreqHz (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINTN               ClockId,
  OUT UINT32              *FreqHz)
{
  if (FreqHz != NULL) {
    *FreqHz = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubSelectExternalSource (
  IN EFI_CLOCK_PROTOCOL  *This,
  IN UINTN               ClockId,
  IN UINT32              FreqHz,
  IN UINT32              Source,
  IN UINT32              Divider,
  IN UINT32              VAL_M,
  IN UINT32              VAL_N,
  IN UINT32              VAL_2D)
{
  DEBUG ((
    DEBUG_ERROR,
    "ClockStub: SelectExternalSource(0x%lx, %u Hz, src %u, div %u, m %u, n %u, 2d %u) -> no-op\n",
    (UINT64)ClockId,
    FreqHz,
    Source,
    Divider,
    VAL_M,
    VAL_N,
    VAL_2D
    ));

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetPowerDomainId (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  CONST CHAR8         *ClockPowerDomainName,
  OUT UINTN               *ClockPowerDomainId)
{
  if (ClockPowerDomainId != NULL) {
    *ClockPowerDomainId = ClockStubNameId (ClockPowerDomainName);
    DEBUG ((DEBUG_ERROR, "ClockStub: GetClockPowerDomainID(\"%a\") -> 0x%lx\n",
            ClockPowerDomainName, (UINT64)*ClockPowerDomainId));
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubEnablePowerDomain (
  IN EFI_CLOCK_PROTOCOL  *This,
  IN UINTN               ClockPowerDomainId)
{
  DEBUG ((DEBUG_ERROR, "ClockStub: EnableClockPowerDomain(0x%lx) -> no-op\n", (UINT64)ClockPowerDomainId));
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubDisablePowerDomain (
  IN EFI_CLOCK_PROTOCOL  *This,
  IN UINTN               ClockPowerDomainId)
{
  DEBUG ((DEBUG_ERROR, "ClockStub: DisableClockPowerDomain(0x%lx) -> ignored\n", (UINT64)ClockPowerDomainId));
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubEnterLowPowerMode (
  IN EFI_CLOCK_PROTOCOL  *This)
{
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubExitLowPowerMode (
  IN EFI_CLOCK_PROTOCOL  *This)
{
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubSetClockDivider (
  IN EFI_CLOCK_PROTOCOL  *This,
  IN UINTN               ClockId,
  IN UINT32              Divider)
{
  DEBUG ((DEBUG_ERROR, "ClockStub: SetClockDivider(0x%lx, %u) -> no-op\n", (UINT64)ClockId, Divider));
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

/*
 * Resets are destructive by contract ("requires reconfiguration after the
 * reset is deasserted") -- the one member this stub must never fake-success on
 * blindly. No driver in this build reaches it; if one ever does, the log will
 * say so and the caller gets EFI_UNSUPPORTED rather than a silent hardware
 * wedge.
 */
STATIC EFI_STATUS EFIAPI ClockStubResetClock (
  IN EFI_CLOCK_PROTOCOL    *This,
  IN UINTN                 ClockId,
  IN EFI_CLOCK_RESET_TYPE  ResetType)
{
  DEBUG ((DEBUG_WARN, "ClockStub: ResetClock(0x%lx, type %u) refused\n", (UINT64)ClockId, (UINT32)ResetType));
  ClockStubFlushLog ();

  return EFI_UNSUPPORTED;
}

STATIC EFI_STATUS EFIAPI ClockStubResetClockBranch (
  IN EFI_CLOCK_PROTOCOL    *This,
  IN UINTN                 ClockId,
  IN EFI_CLOCK_RESET_TYPE  ResetType)
{
  DEBUG ((DEBUG_WARN, "ClockStub: ResetClockBranch(0x%lx, type %u) refused\n", (UINT64)ClockId, (UINT32)ResetType));
  ClockStubFlushLog ();

  return EFI_UNSUPPORTED;
}

STATIC EFI_STATUS EFIAPI ClockStubInvertClock (
  IN EFI_CLOCK_PROTOCOL  *This,
  IN UINTN               ClockId,
  IN BOOLEAN             Invert)
{
  DEBUG ((DEBUG_WARN, "ClockStub: InvertClock(0x%lx, %u) refused\n", (UINT64)ClockId, (UINT32)Invert));
  ClockStubFlushLog ();

  return EFI_UNSUPPORTED;
}

STATIC EFI_STATUS EFIAPI ClockStubMeasureFreqHz (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINTN               ClockId,
  IN  UINTN               DebugMuxSel,
  OUT UINT32              *FreqHz)
{
  if (FreqHz != NULL) {
    *FreqHz = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

/* CPU perf-level members: nothing in this build sets CPU performance through
 * the clock protocol (CPU frequency arrives via its own drivers), so these
 * return benign defaults. */

STATIC EFI_STATUS EFIAPI ClockStubGetMaxPerfLevel (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  OUT UINT32              *PerfLevel)
{
  if (PerfLevel != NULL) {
    *PerfLevel = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetMinPerfLevel (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  OUT UINT32              *PerfLevel)
{
  if (PerfLevel != NULL) {
    *PerfLevel = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetCpuPerfLevelFrequency (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  IN  UINT32              PerfLevel,
  OUT UINT32              *FrequencyHz,
  OUT UINT32              *RequiredVoltage)
{
  if (FrequencyHz != NULL) {
    *FrequencyHz = 0;
  }

  if (RequiredVoltage != NULL) {
    *RequiredVoltage = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubSetCpuPerfLevel (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  IN  UINT32              PerfLevel,
  OUT UINT32              *FrequencyHz)
{
  DEBUG ((DEBUG_ERROR, "ClockStub: SetCpuPerfLevel(cpu %u, level %u) -> no-op\n", CPU, PerfLevel));

  if (FrequencyHz != NULL) {
    *FrequencyHz = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetCpuPerfLevel (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  OUT UINT32              *PerfLevel)
{
  if (PerfLevel != NULL) {
    *PerfLevel = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetCpuFrequencyLevels (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  OUT UINT32              *FrequencyLevels)
{
  if (FrequencyLevels != NULL) {
    *FrequencyLevels = 1;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

/*
 * A frequency plan of all zeros would mislead a caller iterating it, so the
 * one member that fills a caller-sized table reports "not supported" instead.
 */
STATIC EFI_STATUS EFIAPI ClockStubGetCpuFrequencyPlan (
  IN  EFI_CLOCK_PROTOCOL      *This,
  IN  UINT32                  CPU,
  IN  EFI_CLOCK_FREQ_PLAN_TYPE  *CPUFreqPlan,
  IN  UINT32                   Size)
{
  ClockStubFlushLog ();

  return EFI_UNSUPPORTED;
}

STATIC EFI_STATUS EFIAPI ClockStubSetCpuFrequency (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  IN  UINT32              FrequencyHz,
  OUT UINT32              *ResultFreqHz)
{
  DEBUG ((DEBUG_ERROR, "ClockStub: SetCPUFrequency(cpu %u, %u Hz) -> no-op\n", CPU, FrequencyHz));

  if (ResultFreqHz != NULL) {
    *ResultFreqHz = FrequencyHz;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetCpuFrequency (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  UINT32              CPU,
  OUT UINT32              *FrequencyHz)
{
  if (FrequencyHz != NULL) {
    *FrequencyHz = 0;
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubPostInit (
  IN EFI_CLOCK_PROTOCOL  *This)
{
  DEBUG ((DEBUG_ERROR, "ClockStub: PostInit -> no-op\n"));
  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ClockStubGetClockDividerId (
  IN  EFI_CLOCK_PROTOCOL  *This,
  IN  CONST CHAR8         *ClockDividerName,
  OUT UINTN               *ClockDividerId)
{
  if (ClockDividerId != NULL) {
    *ClockDividerId = ClockStubNameId (ClockDividerName);
    DEBUG ((DEBUG_ERROR, "ClockStub: GetClockDividerID(\"%a\") -> 0x%lx\n",
            ClockDividerName, (UINT64)*ClockDividerId));
  }

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}

/*
 * The protocol instance. Layout must match struct _EFI_CLOCK_PROTOCOL from
 * QcomPkg/Include/Protocol/EFIClock.h (version 0x0000000000010009): Version
 * plus 31 function pointers, 0x100 bytes total.
 */
STATIC EFI_CLOCK_PROTOCOL m_ClockStub = {
  EFI_CLOCK_PROTOCOL_VERSION,
  ClockStubGetClockId,             /* 0x08 GetClockID            */
  ClockStubEnableClock,            /* 0x10 EnableClock           */
  ClockStubDisableClock,           /* 0x18 DisableClock          */
  ClockStubIsClockEnabled,         /* 0x20 IsClockEnabled        */
  ClockStubIsClockOn,              /* 0x28 IsClockOn             */
  ClockStubSetClockFreqHz,         /* 0x30 SetClockFreqHz        */
  ClockStubGetClockFreqHz,         /* 0x38 GetClockFreqHz        */
  ClockStubCalcClockFreqHz,        /* 0x40 CalcClockFreqHz       */
  ClockStubSelectExternalSource,   /* 0x48 SelectExternalSource  */
  ClockStubGetPowerDomainId,       /* 0x50 GetClockPowerDomainID */
  ClockStubEnablePowerDomain,      /* 0x58 EnableClockPowerDomain */
  ClockStubDisablePowerDomain,     /* 0x60 DisableClockPowerDomain */
  ClockStubEnterLowPowerMode,      /* 0x68 EnterLowPowerMode     */
  ClockStubExitLowPowerMode,       /* 0x70 ExitLowPowerMode      */
  ClockStubSetClockDivider,        /* 0x78 SetClockDivider       */
  ClockStubResetClock,             /* 0x80 ResetClock            */
  ClockStubGetMaxPerfLevel,        /* 0x88 GetMaxPerfLevel       */
  ClockStubGetMinPerfLevel,        /* 0x90 GetMinPerfLevel       */
  ClockStubGetCpuPerfLevelFrequency, /* 0x98 GetCpuPerfLevelFrequency */
  ClockStubSetCpuPerfLevel,        /* 0xA0 SetCpuPerfLevel       */
  ClockStubGetCpuPerfLevel,        /* 0xA8 GetCpuPerfLevel       */
  ClockStubGetCpuFrequencyLevels,  /* 0xB0 GetCPUFrequencyLevels */
  ClockStubGetCpuFrequencyPlan,    /* 0xB8 GetCPUFrequencyPlan   */
  ClockStubSetCpuFrequency,        /* 0xC0 SetCPUFrequency       */
  ClockStubGetCpuFrequency,        /* 0xC8 GetCPUFrequency       */
  ClockStubPostInit,               /* 0xD0 PostInit              */
  ClockStubGetClockDividerId,      /* 0xD8 GetClockDividerID     */
  ClockStubResetClockBranch,       /* 0xE0 ResetClockBranch      */
  ClockStubInvertClock,            /* 0xE8 InvertClock           */
  ClockStubMeasureFreqHz,          /* 0xF0 MeasureFreqHz         */
  ClockStubGetId,                  /* 0xF8 GetID                 */
};

STATIC_ASSERT (sizeof (EFI_CLOCK_PROTOCOL) == 0x100, "EFI_CLOCK_PROTOCOL layout drifted from EFIClock.h v9");

/*
 * v290: DXE-phase crash forensics. The logdump partition is otherwise only
 * written from PlatformBootManagerAfterConsole (BootManagerLib) -- a driver
 * that wedges during DXE dispatch dies before any log lands on the eMMC, and
 * every v286/v287/v289 wedge was exactly that kind of blind spot. This timer
 * replays BootManagerLib's RamoopsWriteStageToLogdump (same staging layout:
 * "RMX1" magic, Used at +8, text at +0x18 of 0xA20D0000) every 3 seconds, so
 * a wedge leaves a snapshot at most 3 s stale. Timer events stop firing at
 * ExitBootServices, so the loader's own writes are never interleaved.
 */
#define CLOCKSTUB_STAGE_BASE 0x00A20D0000ULL
#define CLOCKSTUB_STAGE_TEXT 0x18

STATIC EFI_EVENT m_ClockStubFlushTimer;

STATIC
EFI_BLOCK_IO_PROTOCOL *
ClockStubFindLogdump (
  VOID
  )
{
  EFI_STATUS   Status;
  EFI_HANDLE   *Handles;
  UINTN        Count;
  UINTN        Index;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    EFI_PARTITION_INFO_PROTOCOL  *Info;
    EFI_BLOCK_IO_PROTOCOL        *BlockIo;

    Status = gBS->HandleProtocol (Handles[Index], &gEfiPartitionInfoProtocolGuid, (VOID **)&Info);
    if (EFI_ERROR (Status) || (Info->Type != PARTITION_TYPE_GPT)) {
      continue;
    }

    if (StrnCmp (Info->Info.Gpt.PartitionName, L"logdump", 36) != 0) {
      continue;
    }

    Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
    if (!EFI_ERROR (Status)) {
      return BlockIo;
    }
  }

  return NULL;
}

STATIC
VOID
ClockStubFlushLog (
  VOID
  )
{
  volatile UINT32        *StageHdr;
  STATIC CHAR8           Out[0x8100];
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINTN                  Used;
  UINTN                  WriteSize;
  EFI_STATUS             Status;

  StageHdr = (volatile UINT32 *)(UINTN)CLOCKSTUB_STAGE_BASE;
  if (StageHdr[0] != SIGNATURE_32 ('R', 'M', 'X', '1')) {
    return;
  }

  Used = StageHdr[2];
  if (Used > sizeof (Out) - 0x200) {
    Used = sizeof (Out) - 0x200;
  }

  BlockIo = ClockStubFindLogdump ();
  if (BlockIo == NULL) {
    return;
  }

  CopyMem (Out, "RMX2LOG", 8);
  CopyMem (Out + 8, (CONST VOID *)(UINTN)StageHdr, 24);
  CopyMem (Out + 0x20, (VOID *)(UINTN)(CLOCKSTUB_STAGE_BASE + CLOCKSTUB_STAGE_TEXT), Used);

  WriteSize = ALIGN_VALUE (0x20 + Used, BlockIo->Media->BlockSize);
  if (WriteSize > sizeof (Out)) {
    WriteSize = sizeof (Out);
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, 0, WriteSize, Out);
  if (!EFI_ERROR (Status)) {
    BlockIo->FlushBlocks (BlockIo);
  }
}

STATIC
VOID
EFIAPI
ClockStubFlushNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  ClockStubFlushLog ();
}

EFI_STATUS EFIAPI ClockStubDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable)
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle = NULL;

  /* v290: everything this module prints is DEBUG_ERROR so the logdump keeps
   * it (the build's PcdDebugPrintErrorLevel 0x8007EE0F has no INFO bit).
   * "entry" must appear before "published": if entry never prints, the
   * dispatcher never called us and DisplayDxe's clock-config failure is the
   * v286/v287/v289 wedge all by itself. */
  DEBUG ((DEBUG_ERROR, "ClockStub: entry\n"));

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiClockProtocolGuid,
                  &m_ClockStub,
                  NULL
                  );

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "ClockStub: InstallMultipleProtocolInterfaces failed: %r\n", Status));
    return Status;
  }

  DEBUG ((DEBUG_ERROR, "ClockStub: EFI_CLOCK_PROTOCOL published (no-op provider)\n"));

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  ClockStubFlushNotify,
                  NULL,
                  &m_ClockStubFlushTimer
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "ClockStub: flush timer CreateEvent failed: %r\n", Status));
    return EFI_SUCCESS;
  }

  Status = gBS->SetTimer (m_ClockStubFlushTimer, TimerPeriodic, 10000000ULL); /* 1 s */
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "ClockStub: flush timer SetTimer failed: %r\n", Status));
    return EFI_SUCCESS;
  }

  /* The v289/v291 wedge died within 3 s of the stub's entry -- faster than
   * the first periodic flush. Squeeze out one flush right now (before
   * PartitionDxe there is no logdump handle, so it usually no-ops) and keep
   * the 1 s period: the wedge snapshot is then at most 1 s stale, and
   * DisplayDxe's own DEBUG lines reach the dump with it. */
  ClockStubFlushNotify (NULL, NULL);

  DEBUG ((DEBUG_ERROR, "ClockStub: 1 s logdump flush timer armed\n"));

  ClockStubFlushLog ();

  return EFI_SUCCESS;
}
