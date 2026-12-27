/*
 * Distributed under the terms of the MIT License.
 */
#include "Bench.h"

#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <File.h>
#include <FilePanel.h>
#include <LayoutBuilder.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <StatusBar.h>
#include <StringView.h>
#include <Window.h>

#include <atomic>
#include <math.h>
#include <stdio.h>


enum {
	kRun = 'runb',
	kNext = 'next',
	kDone = 'done',
	kSave = 'save'
};


class BenchWindow : public BWindow {
public:
	BenchWindow()
		:
		BWindow(BRect(0, 0, 720, 520), "airBench", B_TITLED_WINDOW,
			B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fPanel(NULL),
		fThread(-1),
		fStop(false),
		fClosing(false)
	{
		BMenuBar* bar = new BMenuBar("menu");
		BMenu* file = new BMenu("File");
		fSaveItem = new BMenuItem("Save results…", new BMessage(kSave), 'S');
		file->AddItem(fSaveItem);
		file->AddSeparatorItem();
		file->AddItem(new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED), 'Q'));
		bar->AddItem(file);

		BString title;
		title.SetToFormat("%s   ·   %u logical CPUs   ·   %u MiB", fRun.cpu.c_str(),
			fRun.cpus, fRun.memoryMiB);
		BStringView* machine = new BStringView("machine", title);
		machine->SetFont(be_bold_font);
		machine->SetToolTip(title);
		machine->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
		machine->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

		BString info;
		info.SetToFormat("%s   ·   %s   ·   %u rendering threads   ·   7 samples per test",
			fRun.arch.c_str(), fRun.revision.c_str(), fRun.workers);
		BStringView* settings = new BStringView("settings", info);
		settings->SetToolTip(info);
		settings->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
		settings->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

		fTable = new BColumnListView("results", 0, B_FANCY_BORDER, false);
		fTable->SetSortingEnabled(false);
		float em = ceilf(be_plain_font->StringWidth("M"));
		const char* headings[] = { "Group", "Workload", "Median", "Unit", "MAD", "Speed vs first" };
		const int widths[] = { 9, 19, 10, 8, 7, 12 };
		for (int i = 0; i < 6; i++) {
			alignment align = i == 2 || i >= 4 ? B_ALIGN_RIGHT : B_ALIGN_LEFT;
			fTable->AddColumn(new BStringColumn(headings[i], widths[i] * em,
				5 * em, 40 * em, B_TRUNCATE_END, align), i);
		}
		fTable->SetExplicitMinSize(BSize(36 * em, 12 * em));
		for (int i = 0; i < kCount; i++) {
			const Workload& w = kWorkloads[i];
			BRow* row = new BRow();
			row->SetField(new BStringField(w.category), 0);
			row->SetField(new BStringField(w.name), 1);
			row->SetField(new BStringField("—"), 2);
			row->SetField(new BStringField(w.unit), 3);
			row->SetField(new BStringField("—"), 4);
			row->SetField(new BStringField("—"), 5);
			fTable->AddRow(row);
		}
		fTable->SetToolTip("MAD is the median absolute deviation as a percentage of the median. "
			"Positive speed changes mean faster results.");

		fProgress = new BStatusBar("progress");
		fProgress->SetMaxValue(kCount);
		fProgress->SetTo(0, "Ready. The first complete run sets the baseline.");
		fSave = new BButton("Save results…", new BMessage(kSave));
		fStart = new BButton("Run benchmarks", new BMessage(kRun));
		fStart->MakeDefault(true);
		fSave->SetEnabled(false);
		fSaveItem->SetEnabled(false);
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.Add(bar)
			.AddGroup(B_VERTICAL)
				.SetInsets(B_USE_WINDOW_SPACING)
				.Add(machine)
				.Add(settings)
				.Add(fTable, 1)
				.Add(fProgress)
				.AddGroup(B_HORIZONTAL)
					.Add(fSave)
					.AddGlue()
					.Add(fStart)
				.End()
			.End();
		ResizeTo(72 * em, 51 * em);
		CenterOnScreen();
		MoveOnScreen();
		fStart->MakeFocus();
	}

	~BenchWindow()
	{
		delete fPanel;
	}

	bool QuitRequested()
	{
		if (fThread < 0)
			return true;
		fClosing = true;
		_Stop();
		return false;
	}

	void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kRun:
				if (fThread < 0)
					_Start();
				else
					_Stop();
				break;
			case kNext:
			{
				int i = message->GetInt32("index", -1);
				if (fThread < 0 || i < 0 || i >= kCount)
					break;
				if (i > 0)
					_Show(i - 1, message->GetDouble("median", 0), message->GetDouble("mad", 0));
				if (!fStop)
					fProgress->SetTo(i, kWorkloads[i].name);
				break;
			}
			case kDone:
				if (fThread >= 0)
					_Finish();
				break;
			case kSave:
				if (fThread < 0 && !fReport.empty()) {
					if (fPanel == NULL) {
						BMessenger target(this);
						fPanel = new BFilePanel(B_SAVE_PANEL, &target);
					}
					fPanel->SetSaveText("airbench.json");
					fExport = fReport;
					fPanel->Show();
				}
				break;
			case B_SAVE_REQUESTED:
			{
				entry_ref ref;
				const char* name;
				if (fExport.empty() || message->FindRef("directory", &ref) != B_OK
					|| message->FindString("name", &name) != B_OK)
					break;
				BDirectory directory(&ref);
				BFile file(&directory, name, B_CREATE_FILE | B_WRITE_ONLY | B_ERASE_FILE);
				if (file.Write(fExport.data(), fExport.size()) != (ssize_t)fExport.size()
					|| file.Sync() != B_OK) {
					(new BAlert("airBench", "Could not save the results.", "OK"))->Go(NULL);
				}
				break;
			}
			default:
				BWindow::MessageReceived(message);
		}
	}

private:
	static bool _Progress(void* cookie, int index, const BenchRun& run)
	{
		BenchWindow* window = (BenchWindow*)cookie;
		BMessage update(kNext);
		update.AddInt32("index", index);
		if (index > 0) {
			update.AddDouble("median", run.results.back().median);
			update.AddDouble("mad", run.results.back().mad);
		}
		window->PostMessage(&update);
		return !window->fStop;
	}

	static int32 _Worker(void* cookie)
	{
		BenchWindow* window = (BenchWindow*)cookie;
		status_t result = Measure(window->fRun, -1, _Progress, window);
		window->PostMessage(kDone);
		return result;
	}

	void _Start()
	{
		fRun = BenchRun();
		fStop = false;
		fThread = spawn_thread(_Worker, "airBench", B_NORMAL_PRIORITY, this);
		if (fThread < 0 || resume_thread(fThread) != B_OK) {
			if (fThread >= 0)
				kill_thread(fThread);
			fThread = -1;
			fProgress->SetTo(0, "Could not start the benchmark thread.");
			return;
		}
		fSaveItem->SetEnabled(false);
		fSave->SetEnabled(false);
		fStart->SetLabel("Stop");
		fProgress->SetTo(0, "Preparing benchmarks…");
		for (int i = 0; i < kCount; i++) {
			for (int field : { 2, 4, 5 })
				fTable->RowAt(i)->SetField(new BStringField("—"), field);
		}
	}

	void _Stop()
	{
		fStop = true;
		fStart->SetEnabled(false);
		fProgress->SetText("Stopping…");
	}

	void _Show(int i, double value, double mad)
	{
		BRow* row = fTable->RowAt(i);
		BString text;
		text.SetToFormat("%.3f", value);
		row->SetField(new BStringField(text), 2);
		text.SetToFormat("%.1f%%", 100 * mad / value);
		row->SetField(new BStringField(text), 4);
		if (!fBaseline.empty()) {
			double speed = kWorkloads[i].lowerIsBetter ? fBaseline[i] / value : value / fBaseline[i];
			text.SetToFormat("%+.1f%%", 100 * (speed - 1));
			row->SetField(new BStringField(text), 5);
		}
	}

	void _Finish()
	{
		status_t status = B_ERROR;
		while (wait_for_thread(fThread, &status) == B_INTERRUPTED) {}
		fThread = -1;
		if (fClosing) {
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		fStart->SetLabel("Run again");
		fStart->SetEnabled(true);
		if (status == B_OK && !fStop) {
			_Show(kCount - 1, fRun.results.back().median, fRun.results.back().mad);
			if (fBaseline.empty()) {
				for (const Result& r : fRun.results)
					fBaseline.push_back(r.median);
			}
			double total = 0;
			for (const Result& r : fRun.results) {
				double ratio = r.median / fBaseline[r.index];
				total += log(kWorkloads[r.index].lowerIsBetter ? 1 / ratio : ratio);
			}
			BString label;
			label.SetToFormat("Complete. Speed index %.1f   ·   First run 100", 100 * exp(total / kCount));
			fProgress->SetTo(kCount, label);
			fReport = fRun.JSON();
			fSaveItem->SetEnabled(true);
			fSave->SetEnabled(true);
		} else {
			BString label("Stopped. Partial results cannot be saved.");
			if (!fStop)
				label.SetToFormat("Failed at %s.", kWorkloads[fRun.results.size()].name);
			fProgress->SetText(label);
		}
	}

	BColumnListView* fTable;
	BStatusBar* fProgress;
	BButton* fStart;
	BButton* fSave;
	BMenuItem* fSaveItem;
	BFilePanel* fPanel;
	thread_id fThread;
	std::atomic<bool> fStop;
	bool fClosing;
	BenchRun fRun;
	std::vector<double> fBaseline;
	std::string fReport;
	std::string fExport;
};


int
main()
{
	BApplication app("application/x-vnd.airOS-airBench");
	(new BenchWindow())->Show();
	app.Run();
	return 0;
}
