#include "core/text.hpp"
#include "core/log.hpp"
#include "ui/page.hpp"
#include <array>
#include <algorithm>
namespace fpga::ui {
namespace {
class FirmwarePage final : public Page {
    HWND path_{}, part_{}, program_{}, verify_{}, phase_{}, progress_{}, marquee_{};
    std::array<HWND, 3> writers_{};
    std::array<HWND, 2> modes_{};
    std::optional<Device> target_;
    Backend writer_ = Backend::automatic;
    std::wstring stage_;
    std::string progressTail_;
    bool loaderProgress_ = false;
    enum {
        browse = 100,
        program,
        pathChanged,
        partChanged,
        verifyFlash,
        writerFirst = 110,
        modeFirst = 120
    };
    template <std::size_t N>
    void selectRadio(const std::array<HWND, N>& group, std::size_t selected) {
        for (std::size_t i = 0; i < N; ++i) {
            check(group[i], i == selected);
            const auto style = GetWindowLongPtrW(group[i], GWL_STYLE);
            SetWindowLongPtrW(group[i], GWL_STYLE,
                              i == selected ? style | WS_TABSTOP : style & ~WS_TABSTOP);
        }
    }
    void selectWriter(Backend backend) {
        writer_ = backend;
        selectRadio(writers_, static_cast<std::size_t>(backend));
    }
    void selectMode(Destination destination) {
        selectRadio(modes_, destination == Destination::sram ? 1 : 0);
        EnableWindow(verify_, !busy() && destination == Destination::flash);
    }
    void build() override {
        fixedActivity(194);
        heading(L"Flash", L"Load a bitstream into temporary SRAM or write persistent flash.");
        label(L"&File:", 12, 82, 60);
        path_ = edit(L"", pathChanged, 80, 78, 140, true);
        SendMessageW(path_, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(L"Choose, paste or drop a .bit / .bin file"));
        buttonRight(L"&Choose file...", browse, 78);
        label(L"&Target:", 12, 114, 60);
        std::vector<std::wstring> names;
        for (const auto& part : catalog())
            names.push_back(win::wide(part.name));
        part_ = combo(names, partChanged, 80, 110, 140, true);
        select(part_, 4);
        label(L"Writer:", 12, 146, 60);
        writers_[0] = add(L"BUTTON", L"&Auto", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
                          writerFirst, 80, 142, 56, 26);
        writers_[1] =
            add(L"BUTTON", L"&CH347", BS_AUTORADIOBUTTON, writerFirst + 1, 140, 142, 68, 26);
        writers_[2] = add(L"BUTTON", L"&RS232 / FTDI", BS_AUTORADIOBUTTON, writerFirst + 2, 212,
                          142, 104, 26);
        label(L"Mode:", 326, 146, 40);
        modes_[0] = add(L"BUTTON", L"&Flash (.bin)", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
                        modeFirst, 370, 142, 92, 26);
        modes_[1] =
            add(L"BUTTON", L"&SRAM (.bit)", BS_AUTORADIOBUTTON, modeFirst + 1, 466, 142, 96, 26);
        verify_ = add(L"BUTTON", L"&Verify flash after writing",
                      BS_AUTOCHECKBOX | WS_TABSTOP, verifyFlash, 566, 142, 204, 26);
        check(verify_, true);
        selectMode(Destination::flash);
        program_ = buttonRight(L"&Program FPGA", program, 174);
        SetWindowLongPtrW(program_, GWL_STYLE, GetWindowLongPtrW(program_, GWL_STYLE) | WS_GROUP);
        EnableWindow(program_, FALSE);
        phase_ = control(window_, L"STATIC", L"Ready",
                         SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 915);
        progress_ = control(window_, PROGRESS_CLASSW, L"", 0, 916);
        marquee_ = control(window_, PROGRESS_CLASSW, L"", PBS_MARQUEE, 917);
        ShowWindow(progress_, SW_HIDE);
        ShowWindow(marquee_, SW_HIDE);
        connectionChanged();
    }
    void command(int id, int notification) override {
        if (id == pathChanged && notification == EN_CHANGE) {
            EnableWindow(program_, !busy() && GetWindowTextLengthW(path_) > 0);
            const auto extension = lower(std::filesystem::path(text(path_)).extension().string());
            if (extension == ".bit" || extension == ".bin")
                selectMode(extension == ".bit" ? Destination::sram : Destination::flash);
            return;
        }
        if (id == partChanged && notification == CBN_SELCHANGE) {
            target_.reset();
            return;
        }
        if (id >= writerFirst && id < writerFirst + static_cast<int>(writers_.size()) &&
            notification == BN_CLICKED) {
            const auto backend = static_cast<Backend>(id - writerFirst);
            if (backend != writer_) {
                target_.reset();
            }
            selectWriter(backend);
            return;
        }
        if (notification != BN_CLICKED)
            return;
        if (id >= modeFirst && id < modeFirst + static_cast<int>(modes_.size())) {
            selectMode(id == modeFirst ? Destination::flash : Destination::sram);
            return;
        }
        if (id == browse) {
            if (auto chosen = chooseFile(window_))
                file(*chosen);
            return;
        }
        if (id != program)
            return;
        Firmware firmware{std::filesystem::path(text(path_)),
                          checked(modes_[1]) ? Destination::sram : Destination::flash,
                          win::utf8(text(part_)), target_ ? target_->index : 0, checked(verify_)};
        firmware.validateSettings();
        auto connection = host_.connection();
        connection.backend = writer_;
        connection.validate();
        const wchar_t* confirmation = L"Load the selected firmware into FPGA SRAM?";
        if (firmware.destination == Destination::flash)
            confirmation = firmware.verify
                               ? L"Write and verify persistent flash on the selected FPGA?"
                               : L"Write persistent flash without read-back verification?";
        if (!confirm(window_, confirmation))
            return;
        host_.submit({ProgramRequest{std::move(connection), std::move(firmware),
                                     target_ ? std::optional{target_->dna} : std::nullopt},
                      std::chrono::minutes(15)});
    }

  public:
    using Page::Page;
    void layout() override {
        Page::layout();
        if (!phase_)
            return;
        RECT area{};
        GetClientRect(window_, &area);
        const auto s = [&](int value) { return scaled(window_, value); };
        const int row = s(202);
        const int right = area.right - s(104);
        const int barWidth = std::min(s(180), std::max(0, right - s(330)));
        move(phase_, s(100), row, std::max(0, right - s(108) - barWidth), s(26));
        move(progress_, right - barWidth, row + s(6), barWidth, s(14));
        move(marquee_, right - barWidth, row + s(6), barWidth, s(14));
    }
    void setBusy(bool value, bool cancellable, bool running = true) override {
        Page::setBusy(value, cancellable, running);
        EnableWindow(program_, !value && GetWindowTextLengthW(path_) > 0);
        EnableWindow(verify_, !value && checked(modes_[0]));
        if (value && running) {
            progressTail_.clear();
            loaderProgress_ = false;
            stage_ = L"Starting";
            text(phase_, stage_);
            ShowWindow(progress_, SW_HIDE);
            SendMessageW(marquee_, PBM_SETMARQUEE, TRUE, 30);
            ShowWindow(marquee_, SW_SHOW);
        } else if (!value) {
            SendMessageW(marquee_, PBM_SETMARQUEE, FALSE, 0);
            ShowWindow(progress_, SW_HIDE);
            ShowWindow(marquee_, SW_HIDE);
        }
    }
    void appendLog(const std::string& message) override {
        if (message.starts_with(flashStagePrefix)) {
            const auto stage = message.substr(flashStagePrefix.size());
            stage_ = win::wide(stage);
            text(phase_, stage_);
            loaderProgress_ = stage == "Writing and verifying flash" ||
                              stage == "Writing flash" || stage == "Loading FPGA SRAM";
            progressTail_.clear();
            ShowWindow(progress_, SW_HIDE);
            SendMessageW(marquee_, PBM_SETMARQUEE, TRUE, 30);
            ShowWindow(marquee_, SW_SHOW);
            Page::appendLog(stage + "\n");
            return;
        }
        if (!busy()) {
            Page::appendLog(message);
            return;
        }
        if (!loaderProgress_)
            return;
        // Loader progress arrives in small CR-delimited chunks, often without newlines.
        // Keep only a short tail so a percentage split across chunks is still recognized.
        progressTail_ += message;
        if (progressTail_.size() > 256)
            progressTail_.erase(0, progressTail_.size() - 256);
        const auto percent = progressTail_.rfind('%');
        if (percent == std::string::npos)
            return;
        auto first = percent;
        while (first && percent - first < 3 && progressTail_[first - 1] >= '0' &&
               progressTail_[first - 1] <= '9')
            --first;
        if (first == percent || (first && progressTail_[first - 1] >= '0' &&
                                 progressTail_[first - 1] <= '9'))
            return;
        const int value = std::stoi(progressTail_.substr(first, percent - first));
        if (value > 100)
            return;
        SendMessageW(marquee_, PBM_SETMARQUEE, FALSE, 0);
        ShowWindow(marquee_, SW_HIDE);
        SendMessageW(progress_, PBM_SETPOS, value, 0);
        ShowWindow(progress_, SW_SHOW);
        text(phase_, stage_ + L": " + std::to_wstring(value) + L"%");
        progressTail_.clear();
    }
    void file(const std::filesystem::path& path) override {
        if (!firmwareExtension(path) || !std::filesystem::is_regular_file(path))
            fail("Select one local .bit or .bin firmware file");
        text(path_, std::filesystem::absolute(path).native());
    }
    void target(const Device& device) override {
        target_ = device;
        for (std::size_t i = 0; i < catalog().size(); ++i)
            if (device.part == catalog()[i].name)
                select(part_, static_cast<int>(i));
        selectWriter(host_.connection().backend);
    }
    void connectionChanged() override {
        target_.reset();
        selectWriter(host_.connection().backend);
    }
    void complete(const Result& result) override {
        if (const auto* value = std::get_if<ProgramResult>(&result))
            text(phase_, value->verified ? L"Flash written and verified"
                           : value->destination == Destination::flash ? L"Flash written"
                                                                       : L"SRAM loaded");
    }
};
}
std::unique_ptr<Page> firmwarePage(PageHost& host) {
    return std::make_unique<FirmwarePage>(host);
}
}
