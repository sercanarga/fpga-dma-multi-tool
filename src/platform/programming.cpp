#include "platform/service.hpp"
#include "platform/writer.hpp"
namespace fpga {
ProgramResult program(const ProgramRequest& request, Context& context) {
    const auto stage = [&](std::string_view message) {
        if (context.log)
            context.log(std::string(flashStagePrefix) + std::string(message));
    };
    stage("Checking firmware");
    const auto& firmware = request.firmware;
    firmware.validateSettings();
    const auto image = readFirmware(firmware.path);
    validateImage(image, firmware.destination, firmware.part);
    const auto hash = win::sha256(image);

    win::TemporaryDirectory staging;
    const bool flash = firmware.destination == Destination::flash;
    const bool verify = flash && firmware.verify;
    const auto stagedPath = staging.path() / (flash ? L"firmware.bin" : L"firmware.bit");
    {
        win::Handle file(CreateFileW(stagedPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file)
            fail("Cannot stage firmware: " + win::error());
        DWORD written = 0;
        if (!WriteFile(file.get(), image.data(), static_cast<DWORD>(image.size()), &written,
                       nullptr))
            fail("Cannot stage firmware: " + win::error());
        if (written != image.size())
            fail("Firmware staging was incomplete");
    }
    stage("Connecting writer");
    auto writer = prepareWriter(request.connection, context);
    stage("Checking JTAG target");
    const auto device = scanWriter(context, writer, firmware.index).front();
    if (device.part != firmware.part)
        fail("Connected FPGA does not match selected model");
    if (request.expectedDna && *request.expectedDna != device.dna)
        fail("FPGA DNA changed since selection. Scan again.");
    stage(flash ? (verify ? "Writing and verifying flash" : "Writing flash")
                : "Loading FPGA SRAM");
    std::vector<std::wstring> args{L"--fpga-part", win::wide(firmware.part), L"--index-chain",
                                   std::to_wstring(firmware.index)};
    if (flash)
        args.push_back(L"--write-flash");
    if (verify)
        args.push_back(L"--verify");
    args.push_back(stagedPath.native());
    loader(context, writer, args);
    return {device, hash, firmware.destination, verify};
}
TableResult inspect(const InspectRequest& request, Context& context) {
    auto writer = prepareWriter(request.connection, context);
    const auto device = scanWriter(context, writer, request.index).front();
    if (request.expectedDna && *request.expectedDna != device.dna)
        fail("FPGA DNA changed. Scan again.");
    std::vector<std::wstring> base{L"--index-chain", std::to_wstring(request.index)};
    Rows rows;
    if (request.kind == Inspection::registers) {
        std::map<std::string, std::uint32_t> registers;
        for (const std::string name : {"STAT", "CTRL0", "BOOTSTS", "WBSTAR"}) {
            auto args = base;
            args.insert(args.end(), {L"--read-register", win::wide(name)});
            try {
                registers[name] = parseRegister(loader(context, writer, args));
            } catch (const std::exception& error) {
                context.check();
                rows.push_back({name, error.what()});
            }
        }
        if (registers.empty())
            fail("No FPGA configuration register could be read");
        auto decoded = configurationRows(registers);
        rows.insert(rows.end(), decoded.begin(), decoded.end());
    } else {
        auto args = base;
        if (request.kind == Inspection::sensors)
            args.push_back(L"--read-xadc");
        else
            args.insert(args.end(),
                        {L"--detect", L"--write-flash", L"--fpga-part", win::wide(device.part)});
        auto output = loader(context, writer, args);
        rows = request.kind == Inspection::sensors ? sensorRows(output) : flashRows(output);
    }
    return {{"Property", "Value"}, std::move(rows), "FPGA inspection completed"};
}
}
