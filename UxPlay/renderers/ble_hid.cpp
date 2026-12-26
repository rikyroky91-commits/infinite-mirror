/*
 * Infinite Mirror - the PC as a Bluetooth keyboard and mouse (see ble_hid.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Devices.Radios.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ble_hid.h"
#include "hid_report.h"

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace winrt::Windows::Storage::Streams;

/* numbers assigned by the Bluetooth SIG */
enum : uint16_t {
    SERVICE_HID = 0x1812, SERVICE_BATTERY = 0x180F,
    CHAR_BATTERY_LEVEL = 0x2A19, CHAR_HID_INFORMATION = 0x2A4A, CHAR_REPORT_MAP = 0x2A4B, CHAR_CONTROL_POINT = 0x2A4C,
    CHAR_REPORT = 0x2A4D, CHAR_PROTOCOL_MODE = 0x2A4E,
    DESCRIPTOR_REPORT_REFERENCE = 0x2908
};

namespace {

void report (const char *line) {
    std::printf("@@HID %s\n", line);
    std::fflush(stdout);
}

guid uuid (uint16_t number) { return BluetoothUuidHelper::FromShortId(number); }

IBuffer buffer (const uint8_t *data, size_t size) {
    DataWriter w;
    w.WriteBytes(array_view<const uint8_t>(data, data + size));
    return w.DetachBuffer();
}

IBuffer buffer (std::initializer_list<uint8_t> bytes) { return buffer(bytes.begin(), bytes.size()); }

struct Failure { std::string why; };

class Peripheral {
public:
    void Run ();
    void Quit () {
        {
            std::lock_guard<std::mutex> guard(lock);
            quit = true;
        }
        wake.notify_all();
    }

private:
    std::mutex lock;
    std::condition_variable wake;
    bool quit = false, changed = false;
    hid_state_t state{};

    GattServiceProvider hid{ nullptr }, battery{ nullptr };
    GattLocalCharacteristic reports[4]{ nullptr, nullptr, nullptr, nullptr };       /* by report id */

    static void OnInput (const im_input_event_t *event, void *user);
    GattServiceProvider Service (uint16_t number, const char *what);
    GattLocalCharacteristic Add (const GattServiceProvider &service, uint16_t number, GattCharacteristicProperties properties,
                                 const IBuffer &value);
    void AddReport (uint8_t id, uint8_t size);
    void Publish ();
    void Serve ();
};

/* from the window: never blocks */
void Peripheral::OnInput (const im_input_event_t *event, void *user) {
    Peripheral *self = (Peripheral *) user;
    {
        std::lock_guard<std::mutex> guard(self->lock);
        hid_event(&self->state, event);
    }
    self->wake.notify_all();
}

GattServiceProvider Peripheral::Service (uint16_t number, const char *what) {
    auto r = GattServiceProvider::CreateAsync(uuid(number)).get();
    if (r.Error() != BluetoothError::Success) {
        throw Failure{ std::string("Windows does not allow the ") + what + " service (error " + std::to_string((int) r.Error()) + ")" };
    }
    return r.ServiceProvider();
}

/* everything asks for an encrypted link: that is what makes the phone offer to pair */
GattLocalCharacteristic Peripheral::Add (const GattServiceProvider &service, uint16_t number,
                                         GattCharacteristicProperties properties, const IBuffer &value) {
    GattLocalCharacteristicParameters p;
    p.CharacteristicProperties(properties);
    p.ReadProtectionLevel(GattProtectionLevel::EncryptionRequired);
    p.WriteProtectionLevel(GattProtectionLevel::EncryptionRequired);
    if (value) p.StaticValue(value);
    auto r = service.Service().CreateCharacteristicAsync(uuid(number), p).get();
    if (r.Error() != BluetoothError::Success) throw Failure{ "a Bluetooth characteristic could not be created" };
    return r.Characteristic();
}

void Peripheral::AddReport (uint8_t id, uint8_t size) {
    auto c = Add(hid, CHAR_REPORT, GattCharacteristicProperties::Read | GattCharacteristicProperties::Notify, nullptr);
    GattLocalDescriptorParameters d;
    d.ReadProtectionLevel(GattProtectionLevel::EncryptionRequired);
    d.StaticValue(buffer({ id, 1 }));                         /* 1 = input report */
    if (c.CreateDescriptorAsync(uuid(DESCRIPTOR_REPORT_REFERENCE), d).get().Error() != BluetoothError::Success) {
        throw Failure{ "a Bluetooth descriptor could not be created" };
    }
    c.ReadRequested([size](const GattLocalCharacteristic &, const GattReadRequestedEventArgs &args) -> fire_and_forget {
        auto deferral = args.GetDeferral();
        try {
            auto request = co_await args.GetRequestAsync();
            const uint8_t nothing[8] = {};
            if (request) request.RespondWithValue(buffer(nothing, size));
        } catch (const hresult_error &) {
        }
        deferral.Complete();
    });
    c.SubscribedClientsChanged([this](const GattLocalCharacteristic &, const auto &) {
        {
            std::lock_guard<std::mutex> guard(lock);
            changed = true;
        }
        wake.notify_all();
    });
    reports[id] = c;
}

void Peripheral::Publish () {
    auto adapter = BluetoothAdapter::GetDefaultAsync().get();
    if (!adapter) throw Failure{ "this PC has no Bluetooth" };
    auto radio = adapter.GetRadioAsync().get();
    if (radio && radio.State() != winrt::Windows::Devices::Radios::RadioState::On) throw Failure{ "Bluetooth is off" };
    if (!adapter.IsLowEnergySupported() || !adapter.IsPeripheralRoleSupported()) {
        throw Failure{ "this Bluetooth adapter cannot act as a keyboard" };
    }
    const auto read = GattCharacteristicProperties::Read;
    hid = Service(SERVICE_HID, "keyboard and mouse");
    const auto protocol = Add(hid, CHAR_PROTOCOL_MODE, read | GattCharacteristicProperties::WriteWithoutResponse, nullptr);
    protocol.ReadRequested([](const GattLocalCharacteristic &, const GattReadRequestedEventArgs &args) -> fire_and_forget {
        auto deferral = args.GetDeferral();
        try {
            auto request = co_await args.GetRequestAsync();
            if (request) request.RespondWithValue(buffer({ 1 }));          /* report protocol */
        } catch (const hresult_error &) {
        }
        deferral.Complete();
    });
    Add(hid, CHAR_REPORT_MAP, read, buffer(hid_report_map, hid_report_map_size));
    Add(hid, CHAR_HID_INFORMATION, read, buffer({ 0x11, 0x01, 0x00, 0x03 }));   /* HID 1.11, no country, can wake */
    Add(hid, CHAR_CONTROL_POINT, GattCharacteristicProperties::WriteWithoutResponse, nullptr);
    AddReport(HID_KEYBOARD, HID_KEYBOARD_SIZE);
    AddReport(HID_MOUSE, HID_MOUSE_SIZE);
    AddReport(HID_CONSUMER, HID_CONSUMER_SIZE);
    /* the profile wants a battery too: it is a PC, always full */
    battery = Service(SERVICE_BATTERY, "battery");
    Add(battery, CHAR_BATTERY_LEVEL, read, buffer({ 100 }));

    GattServiceProviderAdvertisingParameters quiet, visible;
    quiet.IsConnectable(false);
    quiet.IsDiscoverable(false);
    battery.StartAdvertising(quiet);
    visible.IsConnectable(true);
    visible.IsDiscoverable(true);
    hid.StartAdvertising(visible);
    /* accepted is not yet on air (it even passes through "aborted" while it starts) */
    for (int i = 0; i < 40 && hid.AdvertisementStatus() != GattServiceProviderAdvertisementStatus::Started; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto status = hid.AdvertisementStatus();
    if (status != GattServiceProviderAdvertisementStatus::Started &&
        status != GattServiceProviderAdvertisementStatus::StartedWithoutAllAdvertisementData) {
        throw Failure{ "Windows did not make the PC visible (state " + std::to_string((int) status) + ")" };
    }
}

/* sends the reports, one at a time: the link sets the pace, movements add up meanwhile */
void Peripheral::Serve () {
    bool connected = false;
    std::unique_lock<std::mutex> l(lock);
    changed = true;
    while (!quit) {
        if (changed) {
            changed = false;
            l.unlock();
            bool now = reports[HID_MOUSE].SubscribedClients().Size() > 0 || reports[HID_KEYBOARD].SubscribedClients().Size() > 0;
            if (now != connected) {
                const im_input_target_t target = { OnInput, this, true };
                {
                    std::lock_guard<std::mutex> guard(lock);
                    hid_reset(&state);
                }
                im_input_set_target(now ? &target : nullptr);
                report(now ? "connected" : "waiting");
                connected = now;
            }
            l.lock();
            continue;
        }
        hid_report_t r;
        if (connected && hid_pop(&state, &r)) {
            l.unlock();
            try {
                reports[r.id].NotifyValueAsync(buffer(r.data, r.size)).get();
            } catch (const hresult_error &) {                 /* the phone has just gone: the event will tell */
            }
            l.lock();
            continue;
        }
        wake.wait(l);
    }
    l.unlock();
    if (connected) {
        im_input_set_target(nullptr);
        hid_release_all(&state);                              /* no key may stay down on the phone */
        hid_report_t r;
        while (hid_pop(&state, &r)) {
            try {
                reports[r.id].NotifyValueAsync(buffer(r.data, r.size)).get();
            } catch (const hresult_error &) {
                break;
            }
        }
    }
}

void Peripheral::Run () {
    try {
        init_apartment();
        Publish();
        report("waiting");
        Serve();
        report("off");
    } catch (const Failure &f) {
        report(("unavailable " + f.why).c_str());
    } catch (const hresult_error &e) {
        char text[64];
        std::snprintf(text, sizeof(text), "unavailable Bluetooth error 0x%08X", (unsigned) e.code());
        report(text);
    }
    try {
        if (hid) hid.StopAdvertising();
        if (battery) battery.StopAdvertising();
    } catch (const hresult_error &) {
    }
}

std::mutex control;
std::thread thread;
Peripheral *peripheral = nullptr;

} /* namespace */

extern "C" void ble_hid_start (void) {
    std::lock_guard<std::mutex> guard(control);
    if (peripheral) return;
    peripheral = new Peripheral();
    thread = std::thread([p = peripheral] { p->Run(); });
}

extern "C" void ble_hid_stop (void) {
    std::lock_guard<std::mutex> guard(control);
    if (!peripheral) return;
    peripheral->Quit();
    thread.join();
    delete peripheral;
    peripheral = nullptr;
}
