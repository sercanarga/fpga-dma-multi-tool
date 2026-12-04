#include "core/log.hpp"
#include "core/text.hpp"
#include "ui/page.hpp"
#include <algorithm>
#include <array>
#include <charconv>
namespace fpga::ui {
namespace {
LRESULT CALLBACK drawSeparator(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR,
                               DWORD_PTR) noexcept {
    if (message == WM_PAINT || message == WM_PRINTCLIENT) {
        PAINTSTRUCT paint{};
        const auto dc = message == WM_PAINT ? BeginPaint(window, &paint) : reinterpret_cast<HDC>(wp);
        RECT bounds{};
        GetClientRect(window, &bounds);

        HIGHCONTRASTW contrast{sizeof(contrast), 0, nullptr};
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
            FillRect(dc, &bounds, GetSysColorBrush(COLOR_BTNTEXT));
        } else {
            const auto background = GetSysColor(COLOR_BTNFACE);
            const auto shadow = GetSysColor(COLOR_3DSHADOW);
            const auto blend = [](int base, int accent) { return (2 * base + accent) / 3; };
            const auto previous = SetDCBrushColor(
                dc, RGB(blend(GetRValue(background), GetRValue(shadow)),
                        blend(GetGValue(background), GetGValue(shadow)),
                        blend(GetBValue(background), GetBValue(shadow))));
            FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            SetDCBrushColor(dc, previous);
        }
        if (message == WM_PAINT)
            EndPaint(window, &paint);
        return 0;
    }
    return DefSubclassProc(window, message, wp, lp);
}

class FirmwarePage final : public Page {
    enum Stage : std::size_t { firmware, jtag, erase, write, verify, stageCount };
    struct StageView {
        HWND label{}, bar{};
    };
    HWND path_{}, part_{}, program_{}, verify_{}, marquee_{};
    std::array<StageView, stageCount> stages_{};
    std::array<HWND, 3> writers_{};
    std::array<HWND, 2> modes_{};
    std::optional<Device> target_;
    bool manualPart_ = false;
    Backend writer_ = Backend::automatic;
    std::optional<Stage> activeStage_;
    std::string loaderLine_;
    bool programming_ = false, hasRun_ = false, showFlash_ = true, showVerify_ = true;
    bool previousCr_ = false, lineStart_ = true;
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
    void updateProgramButton() {
        EnableWindow(program_, !busy() && GetWindowTextLengthW(path_) > 0 &&
                                   selection(part_) >= 0);
    }
    void clearDetectedTarget() {
        if (!target_)
            return;
        target_.reset();
        select(part_, -1);
        updateProgramButton();
    }
    void applyTarget(const Device& device) {
        const auto& parts = catalog();
        const auto match = std::find_if(parts.begin(), parts.end(),
                                        [&](const Part& part) { return device.part == part.name; });
        if (match == parts.end())
            return;
        target_ = device;
        select(part_, static_cast<int>(match - parts.begin()));
        updateProgramButton();
    }
    void selectMode(Destination destination) {
        selectRadio(modes_, destination == Destination::sram ? 1 : 0);
        EnableWindow(verify_, !busy() && destination == Destination::flash);
        if (marquee_ && !hasRun_)
            updateStageOptions();
    }
    const wchar_t* stageName(Stage stage) const {
        constexpr std::array names{L"Firmware", L"Writer and JTAG", L"Erase flash", L"Write flash",
                                    L"Verify flash"};
        return stage == write && !showFlash_ ? L"Load SRAM" : names[stage];
    }
    void updateStageOptions() {
        showFlash_ = checked(modes_[0]);
        showVerify_ = showFlash_ && checked(verify_);
        for (const auto index : {erase, verify}) {
            ShowWindow(stages_[index].label, showFlash_ ? SW_SHOW : SW_HIDE);
            ShowWindow(stages_[index].bar, showFlash_ ? SW_SHOW : SW_HIDE);
        }
        for (std::size_t index = 0; index < stages_.size(); ++index) {
            const auto stage = static_cast<Stage>(index);
            setStage(stage, stage == verify && !showVerify_ ? L"Off" : L"", 0);
        }
        layout();
    }
    void setStage(Stage stage, std::wstring_view status, int percent) {
        const auto& view = stages_[stage];
        std::wstring label = stageName(stage);
        if (!status.empty())
            label += L" · " + std::wstring(status);
        text(view.label, label);
        SendMessageW(view.bar, PBM_SETPOS, percent, 0);
    }
    void stopMarquee() {
        SendMessageW(marquee_, PBM_SETMARQUEE, FALSE, 0);
        ShowWindow(marquee_, SW_HIDE);
    }
    void startStage(Stage stage) {
        if (activeStage_ && stage <= *activeStage_)
            return;
        if (activeStage_) {
            for (auto index = static_cast<std::size_t>(*activeStage_); index < stage; ++index)
                if (showFlash_ || index != erase)
                    setStage(static_cast<Stage>(index), L"Done", 100);
        }
        activeStage_ = stage;
        setStage(stage, L"Working", 0);
        layout();
        SetWindowPos(marquee_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SendMessageW(marquee_, PBM_SETMARQUEE, TRUE, 30);
        ShowWindow(marquee_, SW_SHOW);
    }
    void loaderProgress(std::string_view line) {
        if (showVerify_ && line.starts_with("Verifying write")) {
            startStage(verify);
            return;
        }
        std::optional<Stage> stage;
        if (showFlash_ && line.starts_with("Erasing: ["))
            stage = erase;
        else if (showFlash_ && line.starts_with("Writing: ["))
            stage = write;
        else if (showVerify_ && line.starts_with("Reading: ["))
            stage = verify;
        else if (!showFlash_ && line.starts_with("Load SRAM: ["))
            stage = write;
        if (!stage || !line.ends_with('%'))
            return;
        const auto start = line.rfind(' ');
        if (start == line.npos)
            return;
        auto value = line.substr(start + 1, line.size() - start - 2);
        const auto integer = value.substr(0, value.find('.'));
        int percent = 0;
        const auto [end, error] = std::from_chars(integer.data(), integer.data() + integer.size(), percent);
        if (error != std::errc{} || end != integer.data() + integer.size() || percent < 0 || percent > 100)
            return;
        startStage(*stage);
        if (*stage == *activeStage_) {
            stopMarquee();
            setStage(*stage, std::to_wstring(percent) + L"%", percent);
        }
    }
    void build() override {
        fixedActivity(220, 54);
        heading(L"Flash", L"Load a bitstream into temporary SRAM or write persistent flash.");
        label(L"&File:", form::margin, form::firstRow + form::labelOffset, 60);
        path_ = edit(L"", pathChanged, form::fieldLeft, form::firstRow, 140, true);
        SendMessageW(path_, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(L"Choose, paste or drop a .bit / .bin file"));
        buttonRight(L"&Choose file...", browse, form::firstRow);
        constexpr auto targetRow = form::firstRow + form::rowHeight;
        label(L"&Target:", form::margin, targetRow + form::labelOffset, 60);
        std::vector<std::wstring> names;
        for (const auto& part : catalog())
            names.push_back(win::wide(part.name));
        part_ = combo(names, partChanged, form::fieldLeft, targetRow, 140, true);
        select(part_, 4);
        program_ = buttonRight(L"&Program FPGA", program, targetRow);
        EnableWindow(program_, FALSE);
        constexpr auto optionsRow = targetRow + form::rowHeight;
        const auto optionLabel = [&](const wchar_t* title, int x, int width) {
            add(L"STATIC", title, SS_LEFT | SS_CENTERIMAGE, 0, x, optionsRow, width, 26);
        };
        const auto separator = [&](int x) {
            const auto line = add(L"STATIC", L"", SS_LEFT, 0, x, optionsRow + 6, 1, 14);
            if (!SetWindowSubclass(line, drawSeparator, 0, 0))
                fail("Cannot draw flash option separator");
        };
        optionLabel(L"Writer:", form::margin, 60);
        writers_[0] = add(L"BUTTON", L"&Auto", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
                          writerFirst, form::fieldLeft, optionsRow, 53, 26);
        writers_[1] =
            add(L"BUTTON", L"&CH347", BS_AUTORADIOBUTTON, writerFirst + 1, 136, optionsRow, 65, 26);
        writers_[2] = add(L"BUTTON", L"&RS232 / FTDI", BS_AUTORADIOBUTTON, writerFirst + 2, 204,
                          optionsRow, 101, 26);
        separator(315);
        optionLabel(L"Mode:", 326, 40);
        modes_[0] = add(L"BUTTON", L"&Flash (.bin)", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
                        modeFirst, 370, optionsRow, 90, 26);
        modes_[1] =
            add(L"BUTTON", L"&SRAM (.bit)", BS_AUTORADIOBUTTON, modeFirst + 1, 464, optionsRow, 93, 26);
        separator(567);
        optionLabel(L"Verify flash after writing:", 578, 140);
        verify_ = add(L"BUTTON", L"&Verify", BS_AUTOCHECKBOX | WS_GROUP | WS_TABSTOP,
                      verifyFlash, 722, optionsRow, 54, 26);
        check(verify_, true);
        selectMode(Destination::flash);
        for (std::size_t i = 0; i < stages_.size(); ++i) {
            stages_[i].label = control(window_, L"STATIC", stageName(static_cast<Stage>(i)),
                                       SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, 930 + static_cast<int>(i));
            stages_[i].bar = control(window_, PROGRESS_CLASSW, L"", 0, 940 + static_cast<int>(i));
        }
        marquee_ = control(window_, PROGRESS_CLASSW, L"", PBS_MARQUEE, 917);
        ShowWindow(marquee_, SW_HIDE);
        connectionChanged();
    }
    void command(int id, int notification) override {
        if (id == pathChanged && notification == EN_CHANGE) {
            updateProgramButton();
            const auto extension = lower(std::filesystem::path(text(path_)).extension().string());
            if (extension == ".bit" || extension == ".bin")
                selectMode(extension == ".bit" ? Destination::sram : Destination::flash);
            return;
        }
        if (id == partChanged && notification == CBN_SELCHANGE) {
            target_.reset();
            manualPart_ = true;
            updateProgramButton();
            return;
        }
        if (id >= writerFirst && id < writerFirst + static_cast<int>(writers_.size()) &&
            notification == BN_CLICKED) {
            const auto backend = static_cast<Backend>(id - writerFirst);
            if (backend != writer_)
                clearDetectedTarget();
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
        if (id == verifyFlash && !hasRun_) {
            updateStageOptions();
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
        if (!marquee_)
            return;
        RECT area{};
        GetClientRect(window_, &area);
        const auto s = [&](int value) { return scaled(window_, value); };
        const int count = showFlash_ ? static_cast<int>(stageCount) : 3;
        const int gap = s(12);
        const int available = std::max(0, static_cast<int>(area.right) - gap * (count + 1));
        int column = 0;
        for (std::size_t index = 0; index < stages_.size(); ++index) {
            if (!showFlash_ && (index == erase || index == verify))
                continue;
            const int x = gap * (column + 1) + available * column / count;
            const int width = available * (column + 1) / count - available * column / count;
            move(stages_[index].label, x, s(204), width, s(22));
            move(stages_[index].bar, x, s(230), width, s(progressBarHeight));
            if (activeStage_ == index)
                move(marquee_, x, s(230), width, s(progressBarHeight));
            ++column;
        }
    }
    void setBusy(bool value, bool cancellable, bool running = true) override {
        Page::setBusy(value, cancellable, running);
        updateProgramButton();
        EnableWindow(verify_, !value && checked(modes_[0]));
        if (value && running) {
            hasRun_ = true;
            activeStage_.reset();
            programming_ = false;
            loaderLine_.clear();
            previousCr_ = false;
            lineStart_ = true;
            clearActivity();
            activitySummary(L"Programming in progress");
            for (const auto& stage : stages_)
                SendMessageW(stage.bar, PBM_SETSTATE, PBST_NORMAL, 0);
            updateStageOptions();
            startStage(firmware);
        } else if (!value)
            stopMarquee();
    }
    void appendLog(const std::string& message) override {
        if (message.starts_with(flashStagePrefix)) {
            const auto stage = std::string_view(message).substr(flashStagePrefix.size());
            if (stage == "Connecting writer" || stage == "Checking JTAG target")
                startStage(jtag);
            else if (stage == "Programming") {
                programming_ = true;
                startStage(showFlash_ ? erase : write);
            }
            return;
        }
        // Preserve loader output in the edit control and treat either line ending as a frame.
        // A frame, including its percentage, can span several pipe reads.
        std::string output;
        output.reserve(message.size());
        for (const char ch : message) {
            if (ch == '\r' || ch == '\n') {
                if (programming_ && loaderLine_.size() <= 256)
                    loaderProgress(loaderLine_);
                loaderLine_.clear();
                if (ch == '\r' ? !lineStart_ : !previousCr_)
                    output += '\n';
                previousCr_ = ch == '\r' && !lineStart_;
                lineStart_ = true;
            } else {
                if (programming_ && loaderLine_.size() <= 256)
                    loaderLine_ += ch;
                output += ch;
                previousCr_ = lineStart_ = false;
            }
        }
        Page::appendLog(output);
    }
    void showError(const std::string& message) noexcept override {
        try {
            if (activeStage_ && !busy()) {
                programming_ = false;
                const bool cancelled = message == "Operation cancelled";
                const auto stage = *activeStage_;
                const auto bar = stages_[stage].bar;
                const auto percent = static_cast<int>(SendMessageW(bar, PBM_GETPOS, 0, 0));
                SendMessageW(bar, PBM_SETSTATE, PBST_ERROR, 0);
                // Show a red bar even if the operation never reported a percentage.
                setStage(stage, cancelled ? L"Cancelled" : L"Failed",
                         cancelled && percent == 0 ? 100 : percent);
                activeStage_.reset();
                activitySummary(cancelled ? L"Programming cancelled" : L"Programming failed");
            }
            if (!lineStart_)
                appendLog("\n");
        } catch (...) {
            activeStage_.reset();
        }
        Page::showError(message);
    }
    void file(const std::filesystem::path& path) override {
        if (!firmwareExtension(path) || !std::filesystem::is_regular_file(path))
            fail("Select one local .bit or .bin firmware file");
        text(path_, std::filesystem::absolute(path).native());
    }
    void target(const Device& device) override {
        manualPart_ = false;
        selectWriter(host_.connection().backend);
        applyTarget(device);
    }
    void scanTarget(const Device* device) override {
        if (!device)
            clearDetectedTarget();
        else if (!manualPart_ && writer_ == host_.connection().backend)
            applyTarget(*device);
    }
    void connectionChanged() override {
        clearDetectedTarget();
        selectWriter(host_.connection().backend);
    }
    void complete(const Result& result) override {
        if (const auto* value = std::get_if<ProgramResult>(&result)) {
            for (const auto stage : {firmware, jtag, write})
                setStage(stage, L"Done", 100);
            if (showFlash_)
                setStage(erase, L"Done", 100);
            if (value->verified)
                setStage(verify, L"Done", 100);
            activeStage_.reset();
            programming_ = false;
            activitySummary(win::wide(resultMessage(result)));
        }
    }
};
}
std::unique_ptr<Page> firmwarePage(PageHost& host) {
    return std::make_unique<FirmwarePage>(host);
}
}
