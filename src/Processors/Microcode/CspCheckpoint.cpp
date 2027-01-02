// Each part's checkpoint(CspArchive&): the state a running microcode CSP
// machine needs to go on exactly where it was saved (docs/hardware-csp.md
// section 10, which lists the record's parts in order).  The parts are kept
// together here, away from the classes' behaviour, so the archive for the
// whole machine reads in one place.
//
// Left out on purpose: the monitor's own marks (breakpoints, watchpoints,
// trace sinks, event logs), which belong to the session; the cabling and the
// pointers between parts, which power-on builds again.
#include "Processors/Microcode/CspArchive.h"

#include <mutex>
#include <stdexcept>

#include "Devices/MediaSet.h"
#include "Machine/MachineState.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/DisketteMedium.h"
#include "Processors/Microcode/Attachments/Dlc6Diskette.h"
#include "Processors/Microcode/Attachments/FixedDisk21ed.h"
#include "Processors/Microcode/Attachments/Qic02Drive.h"
#include "Processors/Microcode/Attachments/Tape6157.h"
#include "Processors/Microcode/Attachments/FloppyController.h"
#include "Processors/Microcode/BusCoupler.h"
#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/ControllerProcessor.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Processors/Microcode/MspBridge.h"
#include "Processors/Microcode/ServiceProcessor.h"
#include "Processors/Microcode/TwinaxAdapter.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Processors/Microcode/TwinaxPrinterStation.h"
#include "Processors/MspHardware.h"
#include "Storage/DisketteBackend.h"
#include "Storage/TapeBackend.h"

namespace sim36::processors::microcode {

// ---- plain records -------------------------------------------------------------

void checkpointOf(CspArchive& a, CspConditions& c)
{
    a.io(c.flag);
    a.io(c.positive);
    a.io(c.negative);
    a.io(c.zero);
    a.io(c.carry);
    a.io(c.equal);
}

void checkpointOf(CspArchive& a, CspState& s)
{
    a.section("csp state");
    a.io(s.lsr);
    a.io(s.level);
    a.io(s.interruptedLevel);
    a.io(s.conditions);
    a.io(s.levelEntered);
    a.io(s.prefixPending);
    a.io(s.returnLevel);
    a.io(s.machineCheckPending);
    a.io(s.lsrBadParity);
    a.io(s.storageControlRegisters);
    // One flag per latch in the record.
    std::array<bool, 6> request{};
    for (std::size_t k = 0; k < request.size(); ++k) request[k] = s.request[k];
    a.io(request);
    for (std::size_t k = 0; k < request.size(); ++k) s.request[k] = request[k];
    a.io(s.interruptsEnabled);
    a.io(s.enablePending);
    a.io(s.checksEnabled);
    a.io(s.cspIl5Latch);
    a.io(s.il5InterruptEnabled);
    a.io(s.externalIl5Enabled);
    a.io(s.processorErrorByte);
    a.io(s.storageErrorByte);
    a.io(s.storageControlByte);
    a.io(s.runControl);
    a.io(s.bankAddress);
    a.io(s.baseDisplacementDisabled);
    a.io(s.machineCheckSetRequest);
    a.io(s.machineCheckResetRequest);
    a.io(s.channelRegister);
    a.io(s.channelErrorByte);
    a.io(s.evenParity);
    a.io(s.timerEnabled);
    a.io(s.timerLevelCode);
    a.io(s.ioClocks);
    a.io(s.timerLatch);
    a.io(s.clockTime);
    a.io(s.timerDueAt);
    a.io(s.ioClockBase);
    a.io(s.instructions);
    a.io(s.stop);
    a.io(s.stopAddress);
    a.io(s.stopDetail);
}

void checkpointOf(CspArchive& a, FixedDiskStore& s)
{
    a.io(s.sectors);
    a.io(s.badCheck);
    a.io(s.written);
}

// ---- the processor ---------------------------------------------------------------

void ControlStore::Words::checkpoint(CspArchive& a)
{
    if (a.loading() && listener != nullptr) listener->replacing();
    a.io(words_);
    a.io(badParity_);
}

void ControlStore::checkpoint(CspArchive& a)
{
    a.section("control storage");
    a.expect(installed_, "installed control storage");
    words_.checkpoint(a);
    if (a.loading() && words_.size() < installed_) a.fail("control storage words missing");
}

void CspCore::checkpoint(CspArchive& a)
{
    a.section("csp core");
    settle();
    a.io(prefix_.active);
    a.io(prefix_.controlStorage);
    a.io(prefix_.ea);
    a.io(prefix_.dirty);
    a.io(resumeRequested_);
    a.io(stoppedBeforeInstruction_);
}

void MspBridge::checkpoint(CspArchive& a)
{
    a.section("msp bridge");
    a.io(lastWriteReal_);
    // The storage words with a check recorded, in address order.
    uint64_t n = ecc_.size();
    a.io(n);
    if (!a.loading()) {
        std::map<int, EccHalfword> ordered(ecc_.begin(), ecc_.end());
        for (auto& [real, h] : ordered) {
            int k = real;
            a.io(k);
            a.io(h.data);
            a.io(h.check);
            a.io(h.badHigh);
            a.io(h.badLow);
        }
    } else {
        ecc_.clear();
        for (uint64_t i = 0; i < n; ++i) {
            int k = 0;
            EccHalfword h;
            a.io(k);
            a.io(h.data);
            a.io(h.check);
            a.io(h.badHigh);
            a.io(h.badLow);
            ecc_[k] = h;
        }
    }
    a.io(storageCheck_);
    a.io(temporaryStop_);
    a.io(sync_);
    a.io(levelFiveDue_);
}

void PanelServiceProcessor::checkpoint(CspArchive& a)
{
    a.section("panel");
    a.io(iplOption_);
    a.io(iplStatus_);
    a.io(programCheck_);
    a.io(systemInUse_);
    a.io(consoleCheck_);
    a.io(powerOff_);
}

// ---- the channel and its cards -----------------------------------------------------

void CspAttachment::checkpoint(CspArchive& a)
{
    const std::vector<std::string> d = describe();
    a.fail("a card on the channel cannot be checkpointed yet" + (d.empty() ? std::string() : " (" + d.front() + ")"));
}

void Channel::checkpoint(CspArchive& a)
{
    a.section("channel");
    a.expect(static_cast<uint64_t>(cards_.size()), "the number of cards on the channel");
    if (a.loading()) {
        told_ = 0;
        askAll();
    } else {
        // A card that was not due has not been told the time.
        bringUpCards();
        for (auto& card : cards_) card->noteTime(told_);
    }
    for (auto& card : cards_) card->checkpoint(a);
}

void StorageDevice::checkpoint(CspArchive& a)
{
    const std::vector<std::string> d = describe();
    a.fail("a data storage device cannot be checkpointed yet" + (d.empty() ? std::string() : " (" + d.front() + ")"));
}

void DataStorageAttachment::checkpoint(CspArchive& a)
{
    a.section("data storage attachment");
    a.expect(address_, "the data storage attachment's address");
    a.io(silsbBit_);
    a.io(unattachedRegisters_);
    a.io(select_);
    a.io(load_);
    for (Counters& c : banks_) {
        a.io(c.load);
        a.io(c.block);
        a.io(c.moved);
        a.io(c.exhausted);
        a.io(c.bytes);
        a.io(c.mode);
        a.io(c.device);
        a.io(c.serializer.running);
        auto origin = static_cast<uint64_t>(c.serializer.origin);
        auto next = static_cast<uint64_t>(c.serializer.next);
        auto length = static_cast<uint64_t>(c.serializer.length);
        a.io(origin);
        a.io(next);
        a.io(length);
        c.serializer.origin = static_cast<std::size_t>(origin);
        c.serializer.next = static_cast<std::size_t>(next);
        c.serializer.length = static_cast<std::size_t>(length);
        a.io(c.serializer.withStorage);
        a.io(c.serializer.loaded);
        a.io(c.serializer.how.c);
        a.io(c.serializer.how.e);
        a.io(c.serializer.taken);
        a.io(c.fill);
        a.io(c.preload);
        a.io(c.repeated);
    }
    a.io(control_);
    a.io(ios8_);
    a.io(enabled_);
    a.io(levelOne_);
    a.io(diagnostic_);
    a.io(timerRunning_);
    a.io(timerStart_);
    a.io(timerFired_);
    a.io(timerRequest_);
    a.io(dpcParityCheck_);
    a.io(buffers_);
    a.io(strobedBuffer_);
    a.io(scan_.data);
    a.io(scan_.done);
    a.io(scan_.pointer);
    for (int i = 0; i < kDevices; ++i) {
        a.expect(devices_[i] != nullptr, "device " + std::to_string(i) + " being present");
        if (devices_[i]) devices_[i]->checkpoint(a);
    }
}

void Dlc6Diskette::checkpoint(CspArchive& a)
{
    a.section("diskette card");
    noticeChange();
    a.io(reg_);
    a.io(data_);
    a.io(armed_);
    a.io(armedToProcessor_);
    auto left = static_cast<uint64_t>(left_);
    a.io(left);
    left_ = static_cast<std::size_t>(left);
    a.io(speed_);
    a.io(indexSeen_);
    a.io(measuredAtSpeed_);
    a.io(lastIndex_);
    a.io(stopped_);
    medium_.checkpoint(a);
    fdc_.checkpoint(a);
}

namespace {

void ioTracks(CspArchive& a, std::map<std::pair<int, int>, storage::DisketteTrack>& tracks)
{
    uint64_t n = tracks.size();
    a.io(n);
    auto one = [&a](std::pair<int, int>& at, storage::DisketteTrack& t) {
        a.io(at);
        uint64_t ids = t.ids.size();
        a.io(ids);
        if (a.loading()) t.ids.assign(static_cast<std::size_t>(ids), storage::DisketteSectorId{});
        for (storage::DisketteSectorId& id : t.ids) {
            a.io(id.c);
            a.io(id.h);
            a.io(id.r);
            a.io(id.n);
        }
        a.io(t.data);
        a.io(t.deleted);
        a.io(t.mfm);
    };
    if (!a.loading()) {
        for (auto& [key, t] : tracks) {
            std::pair<int, int> at = key;
            one(at, t);
        }
        return;
    }
    tracks.clear();
    for (uint64_t i = 0; i < n; ++i) {
        storage::DisketteTrack t;
        std::pair<int, int> at{};
        one(at, t);
        tracks[at] = std::move(t);
    }
}

}  // namespace

void DisketteMedium::checkpoint(CspArchive& a)
{
    a.section("diskette medium");
    a.io(wrap_);
    ioTracks(a, wrapTracks_);
    // What the image file does not hold: the tracks and data marks kept in
    // memory, and the whole of an ImageDisk capture, whose file is never
    // written.  A flat image is written through, and the checkpoint's media
    // carry it whole.
    storage::DisketteBackend* medium = drive_ != nullptr ? drive_->medium() : nullptr;
    bool present = medium != nullptr;
    a.io(present);
    if (!present) return;
    if (medium == nullptr) a.fail("the checkpoint has a diskette in the drive, but this drive is empty");
    storage::DisketteBackend::Memory m;
    if (!a.loading()) m = medium->memory();
    a.io(m.capture);
    a.io(m.written);
    a.io(m.formatted);
    a.io(m.labelSectorBytes);
    a.io(m.dataSectorBytes);
    a.io(m.heads);
    a.io(m.cylinders);
    a.io(m.image);
    a.io(m.deleted);
    ioTracks(a, m.held);
    std::string why;
    if (a.loading() && !medium->restoreMemory(m, why)) a.fail("the diskette cannot be restored: " + why);
}

void FloppyController::checkpoint(CspArchive& a)
{
    a.section("floppy controller");
    a.io(command_);
    a.io(result_);
    a.io(lastCommand_);
    a.io(executing_);
    a.io(pending_);
    a.io(dueAt_);
    a.io(interrupt_);
    a.io(interruptEndsWithResult_);
    a.io(senseStatus_);
    a.io(pcn_);
    a.io(head_);
}

void Disk21edAdapter::checkpoint(CspArchive& a)
{
    a.section("21ed adapter");
    a.io(reg_);
    a.io(status_);
    a.io(latch_);
    a.io(liveStatus_);
    a.io(request_);
    a.io(tagRequest_);
    a.io(dataCheck_);
    drive_.checkpoint(a);
}

void FixedDiskDrive::checkpoint(CspArchive& a)
{
    a.section("fixed disk drive");
    a.expect(firstSector_, "the drive's first sector on the volume");
    a.expect(capacity_.megabytes, "the drive's capacity");
    a.io(upToSpeedAt_);
    a.io(seekDoneAt_);
    a.io(cylinder_);
    a.io(head_);
    a.io(seekAddress_);
    a.io(started_);
    a.io(fault_);
    a.io(seekError_);
    a.io(control_);
    a.io(wrap_);
    // A store of its own; a shared one is the control processor's to save.
    a.expect(store_ == &ownStore_, "the drive keeping its own store");
    if (store_ == &ownStore_) a.io(ownStore_);
}

void Tape6157::checkpoint(CspArchive& a)
{
    a.section("6157 tape adapter");
    a.io(reg_);
    a.io(written4B_);
    a.io(control_);
    a.io(data_);
    a.io(causes_);
    a.io(latch_);
    a.io(requests_);
    a.io(wrap44_);
    a.io(sequencer_);
    a.io(dataIn_);
    a.io(recycle_);
    a.io(readyWas_);
    a.io(exceptionWas_);
    a.io(armed_);
    a.io(buffer_);
    a.io(controlLoads_);
    drive_.checkpoint(a);
    // What is on the cable, and where the cartridge's head is: the
    // checkpoint's media section carries the cartridge itself, at load
    // point, so the record puts the head back.
    a.section("6157 cable and cartridge");
    bool plug = tape_ != nullptr && tape_->wrapPlugged();
    a.io(plug);
    storage::ITapeBackend* medium = tape_ != nullptr ? tape_->medium() : nullptr;
    bool cartridge = medium != nullptr;
    a.io(cartridge);
    storage::TapePosition at = cartridge && !a.loading() ? medium->readPosition() : storage::TapePosition{};
    if (cartridge) {
        a.io(at.fileNumber);
        a.io(at.blockNumber);
        a.io(at.atTapeMark);
        a.io(at.beginningOfTape);
        a.io(at.endOfData);
    }
    if (a.loading()) {
        if (tape_ != nullptr) tape_->setWrapPlugged(plug);
        medium = tape_ != nullptr ? tape_->medium() : nullptr;
        if (cartridge && medium == nullptr)
            throw std::runtime_error("microcode CSP checkpoint: the 6157's cartridge is not mounted");
        std::string why;
        if (cartridge && !storage::restoreTapePosition(*medium, at, why))
            throw std::runtime_error("microcode CSP checkpoint: cannot restore the 6157's tape position: " + why);
    }
}

void Qic02Drive::checkpoint(CspArchive& a)
{
    a.section("qic-02 drive");
    a.io(ready_);
    a.io(exception_);
    a.io(online_);
    a.io(request_);
    a.io(resetting_);
    a.io(s0_);
    a.io(s1_);
    a.io(errors_);
    a.io(underruns_);
    a.io(mode_);
    a.io(statusBytes_);
    a.io(snapshot_);
    a.io(pending_);
    a.io(requestByte_);
    a.io(bus_);
    a.io(command_);
    a.io(inData_);
    a.io(erased_);
    a.io(motions_);
    a.io(blocks_);
    a.io(order_);
    uint64_t n = events_.size();
    a.io(n);
    if (a.loading()) events_.assign(static_cast<std::size_t>(n), Pending{});
    for (Pending& e : events_) {
        a.io(e.when);
        a.io(e.order);
        a.io(e.kind);
        a.io(e.arg);
    }
}

// ---- the work station controller -----------------------------------------------------

void BusCoupler::checkpoint(CspArchive& a)
{
    a.section("bus coupler");
    a.expect(address_, "the bus coupler's address");
    a.io(db1_);
    a.io(db2_);
    a.io(counter_);
    a.io(counterMode_);
    a.io(config_);
    a.io(level_);
    a.io(conditions_);
    a.io(enables_);
    a.io(request_);
    a.io(tag_);
    a.io(countHigh_);
    a.io(pacer_);
    a.io(opEndDue_);
    a.io(processorControl_);
    a.io(diagnostic_);
    a.io(diagnosticLoaded_);
    a.io(transparent_);
    a.io(transparentTarget_);
    a.io(ahead_);
    a.io(lines_);
    cspi_->checkpoint(a);
    adapter_->checkpoint(a);
    if (a.loading()) changed_ = true;
}

void ControllerProcessor::checkpoint(CspArchive& a)
{
    a.section("controller processor");
    core_->settle();   // the steps slept through are not in the record
    a.io(state_);
    cs_.checkpoint(a);
    a.io(msp_.scratch);
    a.io(held_);
    core_->checkpoint(a);
    channel_->checkpoint(a);
}

void TwinaxAdapter::checkpoint(CspArchive& a)
{
    a.section("twinax adapter");
    // A chain in flight is a list of host closures; it cannot be written
    // down.  It lasts a few frame times: run on and save again.
    if (!a.loading() && !pending_.empty())
        a.fail("the twinax adapter has a chain in flight (" + std::to_string(pending_.size()) +
               " events); step on a little and save again");
    a.expect(variant_, "the twinax adapter's kind");
    a.io(now_);
    a.io(timerDue_);
    a.io(sequence_);
    if (a.loading()) pending_.clear();
    a.io(ctl_);
    a.io(st1_);
    a.io(st2_);
    a.io(tx_);
    a.io(serdes_);
    a.io(rx_);
    a.io(count_);
    a.io(mask_);
    a.io(enable3_);
    a.io(enable4_);
    a.io(req3_);
    a.io(req4_);
    a.io(timer_);
    a.io(receiving_);
    a.io(receiveErrors_);
}

void TwinaxDisplayStation::checkpoint(CspArchive& a)
{
    a.section("twinax display station");
    a.expect(address_, "the station's address");
    a.io(powered_);
    a.io(buffer_);
    a.io(messageLine_);
    a.io(wide_);
    a.io(addressCounter_);
    a.io(referenceCounter_);
    a.io(cursor_);
    a.io(control_);
    a.io(control2_);
    a.io(indicators_);
    a.io(mode_);
    a.io(modeSet_);
    a.io(busyPolls_);
    a.io(lastWrite_);
    a.io(exception_);
    a.io(responseLevel_);
    a.io(readQueue_);
    {
        std::lock_guard<std::mutex> lock(keyGate_);
        a.io(keys_);
    }
    a.io(commandCounts_);
    a.io(unmodelled_);
    a.io(polls_);
    a.io(keysDelivered_);
    // The key the last answer carried, a Reset waiting for its poll, and
    // the line watch: its time, next check, quiet count and silence.
    a.io(lastKey_);
    a.io(resetPending_);
    a.io(lineResetAfterAnswer_);
    a.io(lineNow_);
    a.io(nextCheck_);
    a.io(polledSinceCheck_);
    a.io(quietCount_);
    a.io(silentChecks_);
    a.io(quietResets_);
    // The status bit that changes with every poll answer.
    a.io(alternate_);
    // A new generation, so the host repaints what was restored.
    if (a.loading()) touch();
}

void TwinaxPrinterStation::checkpoint(CspArchive& a)
{
    a.section("twinax printer station");
    a.expect(address_, "the station's address");
    a.io(powered_);
    a.io(mode_);
    a.io(modeSet_);
    a.io(exception_);
    a.io(responseLevel_);
    a.io(busyNext_);
    a.io(armed_);
    a.io(waiting_);
    a.io(lineNow_);
    a.io(nextTry_);
    a.io(commandCounts_);
    a.io(polls_);
    a.io(blocks_);
    a.io(bytes_);
}

// ---- the whole machine ---------------------------------------------------------------

std::vector<uint8_t> MicrocodeControlProcessor::saveCheckpoint()
{
    CspArchive a;
    checkpoint(a);
    return a.bytes();
}

void MicrocodeControlProcessor::restoreCheckpoint(const std::vector<uint8_t>& record)
{
    // Power-on builds the cards, loads the ROS and resets everything; the
    // record then overwrites what it holds.
    msp_->reset();
    bridge_->resetMsp();
    bringUpControlProcessor();
    CspArchive a(record);
    checkpoint(a);
    if (!a.atEnd()) a.fail("the record goes on past its last part");
}

void MicrocodeControlProcessor::checkpoint(CspArchive& a)
{
    a.section("microcode csp machine");
    core_->settle();   // the steps slept through are not in the record
    std::string model = family_.model;
    a.io(model);
    if (model != family_.model) a.fail("the record is a " + model + "'s, this machine a " + family_.model);

    // Main storage, the ATRs and the MSP's registers.
    a.section("main storage");
    a.expect(m_.backingBytes(), "main storage size");
    std::vector<uint8_t> main;
    if (!a.loading()) main.assign(m_.raw(), m_.raw() + m_.backingBytes());
    a.io(main);
    if (a.loading()) {
        if (main.size() != static_cast<std::size_t>(m_.backingBytes())) a.fail("main storage size");
        std::copy(main.begin(), main.end(), m_.raw());
    }
    a.io(m_.atr);
    a.io(m_.cycles);
    int src = m_.m36Src();
    a.io(src);
    if (a.loading()) m_.restoreM36Src(src);
    machine::MspRegisters& r = m_.msp;
    a.io(r.iar);
    a.io(r.arr);
    a.io(r.xr1);
    a.io(r.xr2);
    a.io(r.wr);
    uint8_t psr = r.psr();
    a.io(psr);
    uint8_t pmr = r.pmr();
    a.io(pmr);
    a.io(r.pactDir);
    a.io(r.pactXr1);
    a.io(r.pactXr2);
    a.io(r.pactIar);
    a.io(r.pactReg);
    a.io(r.pactAtr);
    a.io(r.pactCsp);
    a.io(r.cmr);
    if (a.loading()) {
        r.restorePsr(psr);
        r.setPmr(pmr);   // after the PACT bytes, which hold four of its bits
    }
    // The machine's host-paced clock is the native model's; the microcode
    // CSP keeps its guest time in its own state (CspState::clockTime).
    msp_->checkpoint(a);

    // The CSP.
    a.io(state_);
    cs_.checkpoint(a);
    core_->checkpoint(a);
    bridge_->checkpoint(a);
    panel_->checkpoint(a);
    // The panel card running its own program (section 18.10): its 8051's
    // RAM, registers, timers and serial state, and the card's latches.  The
    // program and the ROS are this host's files, as for every restore.
    a.section("panel card present");
    bool card = card_ != nullptr;
    a.io(card);
    if (a.loading()) {
        if (card && !card_)
            a.fail("the record has the panel card program running; set firmware 5362-panel <path> first");
        if (!card && card_) {
            // Saved with the modelled panel: so it stays here.
            card_.reset();
            cardHost_.reset();
            panel_->attachCard(nullptr);
        }
    }
    if (card) card_->checkpoint(a);
    // The panel shows the CSP's code, before it runs too.
    if (a.loading()) m_.displaySrc(core_->registers().src());
    a.section("run loop");
    a.io(mspDue_);
    a.io(quantumRan_);
    a.io(mspStepFirst_);

    // The channel, then the drives' stores the cards share.
    channel_->checkpoint(a);
    a.section("fixed disk stores");
    if (a.loading()) {
        // The drives hold pointers to their stores: what the record says goes
        // into the stores in place.
        std::map<std::pair<uint8_t, int>, FixedDiskStore> saved;
        a.io(saved);
        for (auto& [drive, store] : fixedDiskStores_) store = FixedDiskStore{};
        for (auto& [drive, store] : saved) fixedDiskStores_[drive] = std::move(store);
    } else {
        a.io(fixedDiskStores_);
    }

    // The display stations on the twinax cables, by port and address.
    a.section("twinax stations");
    std::vector<std::pair<int, int>> where;
    for (int port = 0; port < TwinaxCabling::kPorts; ++port)
        for (int address = 0; address < TwinaxCabling::kAddresses; ++address)
            if (dynamic_cast<TwinaxDisplayStation*>(cabling_.at(port, address)) != nullptr)
                where.emplace_back(port, address);
    std::vector<std::pair<int, int>> saved = where;
    a.io(saved);
    // A bus can have been given to a TWX1 cable, or taken back, since the
    // save.  A saved station that is not here is read and dropped; one that
    // is here and was not saved stays as it powered on.
    for (const auto& [port, address] : saved) {
        TwinaxDisplayStation gone(static_cast<uint8_t>(address & 7));
        auto* station = dynamic_cast<TwinaxDisplayStation*>(cabling_.at(port, address));
        (station != nullptr ? *station : gone).checkpoint(a);
    }

    // The printers.  A record without this part is older: its machine had
    // none, and the ones here stay as they powered on.
    if (a.loading() && a.atEnd()) return;
    a.section("twinax printers");
    where.clear();
    const auto printerAt = [this](int port, int address) {
        return dynamic_cast<TwinaxPrinterStation*>(cabling_.at(port, address));
    };
    for (int port = 0; port < TwinaxCabling::kPorts; ++port)
        for (int address = 0; address < TwinaxCabling::kAddresses; ++address)
            if (printerAt(port, address) != nullptr) where.emplace_back(port, address);
    saved = where;
    a.io(saved);
    struct NoOutput final : TwinaxPrinterStation::Output {
        bool ready() override { return false; }
        bool print(const std::vector<uint8_t>&) override { return false; }
        void cleared() override {}
    } none;
    for (const auto& [port, address] : saved) {
        TwinaxPrinterStation gone(static_cast<uint8_t>(address & 7), 0, none);
        TwinaxPrinterStation* station = printerAt(port, address);
        (station != nullptr ? *station : gone).checkpoint(a);
    }
}

}  // namespace sim36::processors::microcode

namespace sim36::processors {

void MainStorageProcessor::checkpoint(microcode::CspArchive& a)
{
    a.section("msp");
    if (!a.loading() && stoppedAtBreakpoint_)
        a.fail("the MSP is stopped at a breakpoint; step past it and save again");
    if (!a.loading() && abort_ != Abort::None) a.fail("the MSP is inside an instruction");
    a.io(stopped_);
    a.io(stopReason_);
    a.io(instructions_);
    a.io(atPreemptionPoint_);
    a.io(iarWritten_);
    a.io(nextIar_);
    a.io(op1Logical_);
    a.io(op2Logical_);
    a.io(op1Pact_);
    a.io(op2Pact_);
    a.io(taskAtrBase_);
    a.io(compareArmed_);
    a.io(compareHit_);
    a.io(branchTaken_);
    a.io(instructionIar_);
    a.io(instructionOp_);
    a.io(instructionQ_);
    a.expect(hw_ != nullptr, "the MSP's hardware surfaces");
    if (hw_) hw_->checkpoint(a);
}

void MspHardware::checkpoint(microcode::CspArchive& a)
{
    a.section("msp hardware");
    a.expect(generation_, "the MSP card generation");
    for (MspStatusBytes* s : {&status_, &sensed_}) {
        a.io(s->sb0);
        a.io(s->sb1);
        a.io(s->sb2);
        a.io(s->sb4);
        a.io(s->sb5);
        a.io(s->sb6);
        a.io(s->sb7);
        a.io(s->sb8);
    }
    a.io(latch_.cause);
    a.io(latch_.op);
    a.io(latch_.q);
    a.io(latch_.r);
    a.io(latch_.instructionIar);
    a.io(ccr_);
    a.io(acr_);
    a.io(q_);
    a.io(psatr_);
    a.io(psreg_);
    a.io(dir_);
    a.io(prpct_);
    a.io(lcrrLow_);
    a.io(badLsr_);
    a.io(extendedAtr_);
    a.io(other_);
    a.io(stopLatch_);
    a.io(stepMode_);
    a.io(levelFive_);
    a.io(forcedCheck_);
    a.io(checkRequest_);
    a.io(levelFiveDelay_);
    a.io(microsPerInstruction_);
    a.io(instructionsAtStart_);
}

}  // namespace sim36::processors
