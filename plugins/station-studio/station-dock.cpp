#include "station-dock.hpp"
#include "ui-common.hpp"
#include "outputs-dialog.hpp"
#include "slot-dialog.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QTimeEdit>
#include <QDateTime>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QSignalBlocker>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QTextDocument>
#include <QAbstractItemView>
#include <QColor>
#include <QBrush>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace station {

static QString Hm(int minuteOfDay)
{
	minuteOfDay = ((minuteOfDay % kMinutesPerDay) + kMinutesPerDay) % kMinutesPerDay;
	return QString("%1:%2").arg(minuteOfDay / 60, 2, 10, QChar('0')).arg(minuteOfDay % 60, 2, 10, QChar('0'));
}

static QString HmFromSeconds(int64_t localSeconds)
{
	return Hm((int)((localSeconds % kSecondsPerDay) / 60));
}

static QString DurationText(int64_t seconds)
{
	seconds = std::max<int64_t>(0, seconds);
	return QString("%1:%2:%3")
		.arg(seconds / 3600, 2, 10, QChar('0'))
		.arg((seconds / 60) % 60, 2, 10, QChar('0'))
		.arg(seconds % 60, 2, 10, QChar('0'));
}

static QString Describe(const Slot &s)
{
	QString when = Hm(s.startMinute) + QString::fromUtf8(" \u2013 ") + Hm(s.startMinute + s.durationMinutes);
	QString days;
	if (s.date) {
		days = QString::fromStdString(FormatDate(*s.date));
	} else if (s.weekdays == kEveryDay) {
		days = T("Days.Every");
	} else {
		QStringList names;
		for (int wd : kDisplayOrder) {
			if (s.weekdays & (1u << wd)) {
				names << SlotDialog::DayName(wd);
			}
		}
		days = names.join(QString::fromUtf8("\u060C "));
	}
	QString text = QString("%1   %2   [%3 \u2022 %4]")
			       .arg(when, QString::fromStdString(s.title), SlotDialog::KindName(s.kind), days);
	if (!s.enabled) {
		text += "   " + T("Slot.Disabled");
	}
	return text;
}

StationDock::StationDock(QWidget *parent) : QWidget(parent)
{
	stateReadable_ = LoadState(schedule_, settings_);
	if (!stateReadable_) lastError_ = T("Error.LoadState");
	engine_.SetEnabled(settings_.automationEnabled);
	engine_.SetReleaseManualAtNextSlot(settings_.releaseManualAtNextSlot);
	playout_.SetRadioMonitoring(settings_.radioMonitoring);

	BuildUi();
	RefreshScheduleViews();

	timer_ = new QTimer(this);
	connect(timer_, &QTimer::timeout, this, &StationDock::Tick);
	timer_->start(1000);
}

StationDock::~StationDock() = default;

int64_t StationDock::Now() const
{
	const QDateTime now = QDateTime::currentDateTime();
	const QDate d = now.date();
	return ToLocalSeconds(CivilDate{d.year(), d.month(), d.day()}, now.time().msecsSinceStartOfDay() / 1000);
}

void StationDock::BuildUi()
{
	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(12, 12, 12, 12);
	root->setSpacing(8);

	onAir_ = new QLabel;
	QFont onAirFont = onAir_->font();
	onAirFont.setPointSizeF(onAirFont.pointSizeF() > 0 ? onAirFont.pointSizeF() + 3 : 15);
	onAirFont.setBold(true);
	onAir_->setFont(onAirFont);
	onAir_->setTextFormat(Qt::PlainText);
	onAir_->setWordWrap(true);
	next_ = new QLabel;
	next_->setWordWrap(true);
	next_->setTextFormat(Qt::PlainText);
	mode_ = new QLabel;
	warning_ = new QLabel;
	warning_->setWordWrap(true);
	warning_->setStyleSheet("color: #c0392b;");
	warning_->hide();
	auto *statusLine = new QHBoxLayout;
	statusLine->addWidget(mode_, 1);
	clock_ = new QLabel;
	clock_->setLayoutDirection(Qt::LeftToRight);
	statusLine->addWidget(clock_);
	root->addLayout(statusLine);
	root->addWidget(onAir_);
	root->addWidget(next_);
	countdown_ = new QLabel;
	root->addWidget(countdown_);
	progress_ = new QProgressBar;
	progress_->setRange(0, 1000);
	progress_->setTextVisible(false);
	progress_->setFixedHeight(5);
	progress_->hide();
	root->addWidget(progress_);
	root->addWidget(warning_);

	automation_ = new QPushButton;
	automation_->setCheckable(true);
	automation_->setChecked(settings_.automationEnabled);
	auto *automationRow = new QHBoxLayout;
	automationRow->addWidget(automation_, 1);
	connect(automation_, &QPushButton::toggled, this, &StationDock::SetAutomation);

	auto *takeRow = new QHBoxLayout;
	takeList_ = new QComboBox;
	take_ = new QPushButton(T("Dock.Take"));
	takeRow->addWidget(takeList_, 1);
	takeRow->addWidget(take_);
	root->addLayout(takeRow);
	resume_ = new QPushButton(T("Dock.Resume"));
	automationRow->addWidget(resume_);
	root->insertLayout(root->count() - 1, automationRow);
	connect(take_, &QPushButton::clicked, this, &StationDock::TakeManual);
	connect(resume_, &QPushButton::clicked, this, &StationDock::ResumeAutomatic);

	auto *tabs = new QTabWidget;
	tabs->setUsesScrollButtons(true);
	root->addWidget(tabs, 1);

	/* Control room: operational state and activity, without opening dialogs. */
	auto *monitorPage = new QWidget;
	auto *monitorLayout = new QVBoxLayout(monitorPage);
	monitorLayout->setContentsMargins(4, 8, 4, 4);
	auto *monitorHeading = new QHBoxLayout;
	outputSummary_ = new QLabel;
	outputSummary_->setWordWrap(true);
	monitorHeading->addWidget(outputSummary_, 1);
	auto *configure = new QPushButton(T("Monitor.Configure"));
	monitorHeading->addWidget(configure);
	connect(configure, &QPushButton::clicked, this, &StationDock::OpenOutputsDialog);
	monitorLayout->addLayout(monitorHeading);
	outputTable_ = new QTableWidget(4, 4);
	outputTable_->setHorizontalHeaderLabels({T("Monitor.Destination"), T("Outputs.Status"),
						 T("Monitor.Transferred"), T("Monitor.Dropped")});
	outputTable_->verticalHeader()->hide();
	outputTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	outputTable_->horizontalHeader()->setStretchLastSection(true);
	outputTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
	outputTable_->setSelectionMode(QAbstractItemView::NoSelection);
	outputTable_->setAlternatingRowColors(true);
	outputTable_->setMinimumHeight(150);
	monitorLayout->addWidget(outputTable_);
	auto *activityHeading = new QHBoxLayout;
	activityHeading->addWidget(new QLabel(T("Monitor.Activity")), 1);
	auto *clearActivity = new QPushButton(T("Monitor.Clear"));
	activityHeading->addWidget(clearActivity);
	monitorLayout->addLayout(activityHeading);
	activityLog_ = new QPlainTextEdit;
	activityLog_->setReadOnly(true);
	activityLog_->document()->setMaximumBlockCount(250);
	activityLog_->setPlaceholderText(T("Monitor.EmptyActivity"));
	monitorLayout->addWidget(activityLog_, 1);
	connect(clearActivity, &QPushButton::clicked, activityLog_, &QPlainTextEdit::clear);
	tabs->addTab(monitorPage, T("Tab.ControlRoom"));

	/* Week grid + full list */
	auto *weekPage = new QWidget;
	auto *weekLayout = new QVBoxLayout(weekPage);
	auto *resolution = new QComboBox;
 for (int minutes : {60, 30, 15}) resolution->addItem(QString::number(minutes) + " " + T("Slot.Minutes"), minutes);
 resolution->setCurrentIndex(1);
 weekLayout->addWidget(resolution);
 week_ = new QTableWidget(kMinutesPerDay / gridMinutes_, 7);
	week_->setEditTriggers(QAbstractItemView::NoEditTriggers);
	week_->setSelectionMode(QAbstractItemView::SingleSelection);
	week_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
	week_->verticalHeader()->setDefaultSectionSize(22);
	QStringList dayHeaders, hourHeaders;
	for (int wd : kDisplayOrder) {
		dayHeaders << SlotDialog::DayName(wd);
	}
	for (int m = 0; m < kMinutesPerDay; m += gridMinutes_) {
		hourHeaders << Hm(m);
	}
	week_->setHorizontalHeaderLabels(dayHeaders);
	week_->setVerticalHeaderLabels(hourHeaders);
	week_->setToolTip(T("Dock.WeekTip"));
 connect(resolution, &QComboBox::currentIndexChanged, this, [this, resolution]() {
  gridMinutes_ = resolution->currentData().toInt();
  week_->setRowCount(kMinutesPerDay / gridMinutes_);
  QStringList headers;
  for (int m = 0; m < kMinutesPerDay; m += gridMinutes_) headers << Hm(m);
  week_->setVerticalHeaderLabels(headers);
  RefreshScheduleViews();
 });
	weekLayout->addWidget(week_, 3);

	slotList_ = new QListWidget;
	weekLayout->addWidget(slotList_, 2);
	auto *listButtons = new QHBoxLayout;
	auto *add = new QPushButton(T("Dock.Add"));
	auto *edit = new QPushButton(T("Dock.Edit"));
	auto *del = new QPushButton(T("Dock.Delete"));
	listButtons->addWidget(add);
	listButtons->addWidget(edit);
	listButtons->addWidget(del);
	weekLayout->addLayout(listButtons);
	tabs->addTab(weekPage, T("Tab.Week"));

	connect(week_, &QTableWidget::cellDoubleClicked, this, [this](int row, int col) {
		const QStringList ids = week_->item(row, col) ? week_->item(row, col)->data(Qt::UserRole).toStringList()
							      : QStringList();
		if (ids.isEmpty()) {
			AddSlot(kDisplayOrder[col], row * gridMinutes_, false);
			return;
		}
		if (ids.size() == 1) {
			EditSlot(ids.first().toStdString());
			return;
		}
		QMenu menu(this);
		for (const QString &id : ids) {
			const Slot *s = schedule_.Find(id.toStdString());
			if (s) {
				menu.addAction(QString::fromStdString(s->title), this,
					       [this, id]() { EditSlot(id.toStdString()); });
			}
		}
		menu.exec(QCursor::pos());
	});
	auto selectedId = [this]() {
		QListWidgetItem *item = slotList_->currentItem();
		return item ? item->data(Qt::UserRole).toString().toStdString() : std::string();
	};
	connect(add, &QPushButton::clicked, this, [this]() { AddSlot(-1, QTime::currentTime().hour() * 60, false); });
	connect(edit, &QPushButton::clicked, this, [this, selectedId]() {
		const std::string id = selectedId();
		if (!id.empty()) {
			EditSlot(id);
		}
	});
	connect(del, &QPushButton::clicked, this, [this, selectedId]() {
		const std::string id = selectedId();
		if (!id.empty()) {
			DeleteSlot(id);
		}
	});
	connect(slotList_, &QListWidget::itemDoubleClicked, this,
		[this](QListWidgetItem *item) { EditSlot(item->data(Qt::UserRole).toString().toStdString()); });

	/* Single day (shows recurring + one-off airings) */
	auto *dayPage = new QWidget;
	auto *dayLayout = new QVBoxLayout(dayPage);
	day_ = new QDateEdit(QDate::currentDate());
	day_->setCalendarPopup(true);
	day_->setDisplayFormat("dddd yyyy-MM-dd");
	auto *dayToolbar = new QHBoxLayout;
	dayToolbar->addWidget(day_, 1);
	auto *today = new QPushButton(T("Rundown.Today"));
	dayToolbar->addWidget(today);
	connect(today, &QPushButton::clicked, this, [this]() { day_->setDate(QDate::currentDate()); });
	dayLayout->addLayout(dayToolbar);
	dayCoverage_ = new QLabel;
	dayCoverage_->setWordWrap(true);
	dayLayout->addWidget(dayCoverage_);
	dayTable_ = new QTableWidget(0, 4);
	dayTable_->setHorizontalHeaderLabels({T("Rundown.Start"), T("Rundown.End"), T("Rundown.Content"),
					      T("Rundown.Duration")});
	dayTable_->verticalHeader()->hide();
	dayTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	dayTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
	dayTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
	dayTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
	dayTable_->setSelectionMode(QAbstractItemView::SingleSelection);
	dayTable_->setAlternatingRowColors(true);
	dayLayout->addWidget(dayTable_, 1);
	auto *addOneOff = new QPushButton(T("Dock.AddOneOff"));
	dayLayout->addWidget(addOneOff);
	tabs->addTab(dayPage, T("Tab.Day"));
	connect(day_, &QDateEdit::dateChanged, this, &StationDock::RefreshDayView);
	connect(addOneOff, &QPushButton::clicked, this, [this]() { AddSlot(-1, QTime::currentTime().hour() * 60, true); });
	connect(dayTable_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
		if (row < 0 || row >= static_cast<int>(rundown_.size()))
			return;
		const auto &segment = rundown_[row];
		if (segment.occurrence) {
			EditSlot(segment.occurrence->slot.id);
		} else {
			const auto date = day_->date();
			const auto midnight = ToLocalSeconds({date.year(), date.month(), date.day()}, 0);
			AddSlot(-1, static_cast<int>((segment.startSeconds - midnight) / 60), true);
		}
	});

	/* Central media catalog, references only (the files remain on disk). */
 auto *libraryPage = new QWidget;
 auto *libraryLayout = new QVBoxLayout(libraryPage);
	librarySearch_ = new QLineEdit;
	librarySearch_->setPlaceholderText(T("Library.Search"));
	librarySearch_->setClearButtonEnabled(true);
	libraryLayout->addWidget(librarySearch_);
	library_ = new QListWidget;
	library_->setAlternatingRowColors(true);
	library_->setSelectionMode(QAbstractItemView::ExtendedSelection);
	libraryLayout->addWidget(library_, 1);
	connect(librarySearch_, &QLineEdit::textChanged, this, &StationDock::FilterLibrary);
 auto *libraryButtons = new QHBoxLayout;
 auto *importFiles = new QPushButton(T("Library.Import"));
 auto *removeFile = new QPushButton(T("Library.Remove"));
 auto *scheduleFile = new QPushButton(T("Library.Schedule"));
 libraryButtons->addWidget(importFiles);
 libraryButtons->addWidget(removeFile);
 libraryButtons->addWidget(scheduleFile);
 libraryLayout->addLayout(libraryButtons);
	auto *sequenceButton = new QPushButton(T("Library.Sequence"));
	libraryLayout->addWidget(sequenceButton);
	connect(sequenceButton, &QPushButton::clicked, this, &StationDock::ScheduleMediaSequence);
 tabs->addTab(libraryPage, T("Tab.Library"));
 connect(importFiles, &QPushButton::clicked, this, [this]() {
  const auto files = QFileDialog::getOpenFileNames(this, T("Library.Import"));
  for (const auto &file : files) {
   auto path = file.toStdString();
   if (std::find(settings_.mediaLibrary.begin(), settings_.mediaLibrary.end(), path) == settings_.mediaLibrary.end())
    settings_.mediaLibrary.push_back(path);
  }
  Persist();
  RefreshLibrary();
 });
 connect(removeFile, &QPushButton::clicked, this, [this]() {
  auto *item = library_->currentItem();
  if (!item) return;
  auto path = item->data(Qt::UserRole).toString().toStdString();
  auto &files = settings_.mediaLibrary;
  files.erase(std::remove(files.begin(), files.end(), path), files.end());
  Persist();
  RefreshLibrary();
 });
 connect(scheduleFile, &QPushButton::clicked, this, [this]() {
  auto *item = library_->currentItem();
  if (!item) return;
  Slot slot;
  slot.id = schedule_.GenerateId();
  slot.kind = SlotKind::MediaFile;
  slot.target = item->data(Qt::UserRole).toString().toStdString();
  slot.title = QFileInfo(QString::fromStdString(slot.target)).completeBaseName().toStdString();
  slot.startMinute = QTime::currentTime().hour() * 60;
  SlotDialog dialog(slot, this, settings_.mediaLibrary);
  if (dialog.exec() != QDialog::Accepted) return;
  schedule_.entries.push_back(dialog.Result());
  engine_.ForceRefresh();
  Persist();
  RefreshScheduleViews();
 });
 RefreshLibrary();

 /* Settings */
	auto *settingsPage = new QWidget;
	auto *settingsLayout = new QVBoxLayout(settingsPage);
	settingsLayout->addWidget(new QLabel(T("Settings.Fallback")));
	fallback_ = new QComboBox;
	settingsLayout->addWidget(fallback_);
	auto *fallbackHint = new QLabel(T("Settings.FallbackHint"));
	fallbackHint->setWordWrap(true);
	settingsLayout->addWidget(fallbackHint);
	releaseManual_ = new QCheckBox(T("Settings.ReleaseManual"));
	releaseManual_->setChecked(settings_.releaseManualAtNextSlot);
	settingsLayout->addWidget(releaseManual_);
	radioMonitoring_ = new QCheckBox(T("Settings.RadioMonitoring"));
	radioMonitoring_->setChecked(settings_.radioMonitoring);
	settingsLayout->addWidget(radioMonitoring_);
	auto *outputsButton = new QPushButton(T("Menu.Outputs"));
	settingsLayout->addWidget(outputsButton);
	settingsLayout->addStretch();
	tabs->addTab(settingsPage, T("Tab.Settings"));

	connect(fallback_, &QComboBox::activated, this, [this]() {
		settings_.fallbackUuid = fallback_->currentData().toString().toStdString();
  settings_.fallbackScene = fallback_->currentIndex() > 0 ? fallback_->currentText().toStdString() : "";
  engine_.ForceRefresh();
		Persist();
	});
	connect(releaseManual_, &QCheckBox::toggled, this, [this](bool on) {
		settings_.releaseManualAtNextSlot = on;
		engine_.SetReleaseManualAtNextSlot(on);
		Persist();
	});
	connect(radioMonitoring_, &QCheckBox::toggled, this, [this](bool on) {
		settings_.radioMonitoring = on;
		playout_.SetRadioMonitoring(on);
		Persist();
	});
	connect(outputsButton, &QPushButton::clicked, this, &StationDock::OpenOutputsDialog);

	UpdateStatus();
}

void StationDock::RefreshLibrary()
{
 library_->clear();
 for (const auto &file : settings_.mediaLibrary) {
  const QString path = QString::fromStdString(file);
  auto *item = new QListWidgetItem(QFileInfo(path).fileName() + (QFileInfo::exists(path) ? "" : " — " + T("Library.Missing")));
  item->setData(Qt::UserRole, path);
  item->setToolTip(path);
		library_->addItem(item);
	}
	FilterLibrary();
}

void StationDock::FilterLibrary()
{
	const auto query = librarySearch_->text().trimmed();
	for (int i = 0; i < library_->count(); ++i) {
		auto *item = library_->item(i);
		item->setHidden(!item->text().contains(query, Qt::CaseInsensitive) &&
				!item->data(Qt::UserRole).toString().contains(query, Qt::CaseInsensitive));
	}
	for (auto *item : library_->selectedItems()) {
		if (item->isHidden())
			item->setSelected(false);
	}
	if (library_->currentItem() && library_->currentItem()->isHidden())
		library_->setCurrentItem(nullptr);
}

void StationDock::ScheduleMediaSequence()
{
	QDialog dialog(this);
	dialog.setWindowTitle(T("Sequence.Title"));
	dialog.resize(540, 400);
	auto *layout = new QVBoxLayout(&dialog);
	auto *form = new QFormLayout;
	auto *date = new QDateEdit(QDate::currentDate());
	date->setCalendarPopup(true);
	auto *time = new QTimeEdit(QTime::currentTime());
	time->setDisplayFormat("HH:mm");
	form->addRow(T("Slot.OneOff"), date);
	form->addRow(T("Slot.Start"), time);
	layout->addLayout(form);
	auto *table = new QTableWidget(0, 2);
	table->setHorizontalHeaderLabels({T("Rundown.Content"), T("Sequence.Minutes")});
	table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
	table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	table->setSelectionBehavior(QAbstractItemView::SelectRows);
	table->setSelectionMode(QAbstractItemView::SingleSelection);
	table->verticalHeader()->hide();
	layout->addWidget(table, 1);
	const auto addPath = [table](const QString &path) {
		const int row = table->rowCount();
		table->insertRow(row);
		auto *name = new QTableWidgetItem(QFileInfo(path).fileName());
		name->setData(Qt::UserRole, path);
		name->setToolTip(path);
		name->setFlags(name->flags() & ~Qt::ItemIsEditable);
		table->setItem(row, 0, name);
		table->setItem(row, 1, new QTableWidgetItem("30"));
	};
	for (int i = 0; i < library_->count(); ++i) {
		auto *item = library_->item(i);
		if (item->isSelected() && !item->isHidden())
			addPath(item->data(Qt::UserRole).toString());
	}
	auto *buttons = new QHBoxLayout;
	auto *add = new QPushButton(T("Sequence.Add"));
	auto *up = new QPushButton(T("Sequence.Up"));
	auto *down = new QPushButton(T("Sequence.Down"));
	auto *remove = new QPushButton(T("Library.Remove"));
	buttons->addWidget(add);
	buttons->addWidget(up);
	buttons->addWidget(down);
	buttons->addWidget(remove);
	layout->addLayout(buttons);
	connect(add, &QPushButton::clicked, &dialog, [&]() {
		for (const auto &path : QFileDialog::getOpenFileNames(&dialog, T("Library.Import")))
			addPath(path);
	});
	const auto move = [table](int delta) {
		const int from = table->currentRow();
		const int to = from + delta;
		if (from < 0 || to < 0 || to >= table->rowCount())
			return;
		for (int col = 0; col < table->columnCount(); ++col) {
			auto *a = table->takeItem(from, col);
			auto *b = table->takeItem(to, col);
			table->setItem(from, col, b);
			table->setItem(to, col, a);
		}
		table->selectRow(to);
	};
	connect(up, &QPushButton::clicked, &dialog, [move]() { move(-1); });
	connect(down, &QPushButton::clicked, &dialog, [move]() { move(1); });
	connect(remove, &QPushButton::clicked, &dialog, [table]() {
		if (table->currentRow() >= 0)
			table->removeRow(table->currentRow());
	});
	auto *actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	actions->button(QDialogButtonBox::Ok)->setText(T("Library.Sequence"));
	actions->button(QDialogButtonBox::Cancel)->setText(T("Cancel"));
	layout->addWidget(actions);
	connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	connect(actions, &QDialogButtonBox::accepted, &dialog, [&]() {
		std::vector<Schedule::MediaSequenceItem> sequence;
		for (int row = 0; row < table->rowCount(); ++row) {
			const auto path = table->item(row, 0)->data(Qt::UserRole).toString();
			bool valid = false;
			const int duration = table->item(row, 1)->text().toInt(&valid);
			if (!valid || duration < 1 || !QFileInfo(path).isFile()) {
				QMessageBox::warning(&dialog, T("Sequence.Title"), T("Sequence.Invalid"));
				return;
			}
			sequence.push_back({QFileInfo(path).completeBaseName().toStdString(), path.toStdString(), duration});
		}
		const auto d = date->date();
		const auto t = time->time();
		if (!schedule_.AppendMediaSequence({d.year(), d.month(), d.day()}, t.hour() * 60 + t.minute(), sequence)) {
			QMessageBox::warning(&dialog, T("Sequence.Title"), T("Sequence.Invalid"));
			return;
		}
		for (const auto &item : sequence) {
			if (std::find(settings_.mediaLibrary.begin(), settings_.mediaLibrary.end(), item.path) ==
			    settings_.mediaLibrary.end())
				settings_.mediaLibrary.push_back(item.path);
		}
		engine_.ForceRefresh();
		Persist();
		dialog.accept();
	});
	if (dialog.exec() == QDialog::Accepted) {
		day_->setDate(date->date());
		RefreshScheduleViews();
		RefreshLibrary();
	}
}

void StationDock::BindLegacyTargets()
{
 bool changed = false;
 for (auto &slot : schedule_.entries) {
  if (slot.kind != SlotKind::Scene && slot.kind != SlotKind::Source) continue;
  if (!slot.targetUuid.empty()) {
   OBSSourceAutoRelease bound = obs_get_source_by_uuid(slot.targetUuid.c_str());
   if (bound && slot.target != obs_source_get_name(bound)) {
    slot.target = obs_source_get_name(bound);
    changed = true;
   }
   continue;
  }
  OBSSourceAutoRelease source = obs_get_source_by_name(slot.target.c_str());
  if (source && (slot.kind != SlotKind::Scene || obs_scene_from_source(source))) {
   slot.targetUuid = obs_source_get_uuid(source);
   changed = true;
  }
 }
 if (settings_.fallbackUuid.empty() && !settings_.fallbackScene.empty()) {
  OBSSourceAutoRelease source = obs_get_source_by_name(settings_.fallbackScene.c_str());
  if (source && obs_scene_from_source(source)) {
   settings_.fallbackUuid = obs_source_get_uuid(source);
   changed = true;
  }
 }
 if (changed) Persist();
}

void StationDock::RestoreOutputs()
{
 if (!settings_.restoreOutputs) return;
 if (outputRetry_.isValid() && outputRetry_.elapsed() < 30000) return;
 outputRetry_.start();
 for (int bit = 0; bit < 4; ++bit) {
  if (!(settings_.desiredOutputs & (1 << bit))) continue;
  auto target = static_cast<OutputsManager::Target>(bit);
  if (outputs_.Active(target)) continue;
  QString error;
  if (!outputs_.Start(target, settings_, error))
   blog(LOG_WARNING, "[station-studio] Output %d recovery failed", bit);
 }
}

void StationDock::Persist()
{
	if (!stateReadable_ || !SaveState(schedule_, settings_)) {
		blog(LOG_WARNING, "[station-studio] Failed to save schedule");
		lastError_ = T("Error.SaveState");
	}
}

void StationDock::RefreshTakeList()
{
	const QString takeCurrent = takeList_->currentText();
	takeList_->clear();
	fallback_->clear();
	fallback_->addItem(T("Settings.NoFallback"), QString());

	char **names = obs_frontend_get_scene_names();
	for (char **n = names; n && *n; n++) {
		if (PlayoutController::IsManagedScene(*n)) {
			continue;
		}
		const QString name = QString::fromUtf8(*n);
		takeList_->addItem(name);
		OBSSourceAutoRelease source = obs_get_source_by_name(*n);
  if (source) fallback_->addItem(name, QString::fromUtf8(obs_source_get_uuid(source)));
	}
	bfree(names);

	takeList_->setCurrentText(takeCurrent);
	const int fb = fallback_->findData(QString::fromStdString(settings_.fallbackUuid));
	fallback_->setCurrentIndex(fb >= 0 ? fb : 0);
}

void StationDock::RefreshScheduleViews()
{
	week_->clearContents();
	for (const Slot &s : schedule_.entries) {
		if (s.date) {
			continue;
		}
		const QString title = QString::fromStdString(s.title);
		const int firstHour = s.startMinute / gridMinutes_;
		const int lastHour = (s.startMinute + s.durationMinutes - 1) / gridMinutes_; /* may be >= 24 */

		for (int wd = 0; wd < 7; wd++) {
			if (!(s.weekdays & (1u << wd))) {
				continue;
			}
			/* Fill every hour the slot covers, continuing into the next
			   day's column when it runs past midnight. */
			for (int hour = firstHour; hour <= lastHour; hour++) {
				const int rowsPerDay = kMinutesPerDay / gridMinutes_;
				const int row = hour % rowsPerDay;
				const int col = ColumnOfWeekday((wd + hour / rowsPerDay) % 7);
				const QString line = hour == firstHour ? Hm(s.startMinute) + " " + title
								       : QString::fromUtf8("… ") + title;

				QTableWidgetItem *item = week_->item(row, col);
				if (!item) {
					item = new QTableWidgetItem;
					week_->setItem(row, col, item);
				}
				QStringList ids = item->data(Qt::UserRole).toStringList();
				ids << QString::fromStdString(s.id);
				item->setData(Qt::UserRole, ids);
				item->setText(item->text().isEmpty() ? line : item->text() + "\n" + line);
				item->setToolTip(item->text());
				/* Lighter shade for the hours after the start. */
				item->setBackground(!s.enabled          ? QColor(128, 128, 128, 50)
						    : hour == firstHour ? QColor(52, 120, 200, 90)
									: QColor(52, 120, 200, 45));
			}
		}
	}

	std::vector<const Slot *> sorted;
	for (const Slot &s : schedule_.entries) {
		sorted.push_back(&s);
	}
	std::sort(sorted.begin(), sorted.end(), [](const Slot *a, const Slot *b) {
		if (a->date.has_value() != b->date.has_value()) {
			return !a->date.has_value();
		}
		return a->startMinute < b->startMinute;
	});
	slotList_->clear();
	for (const Slot *s : sorted) {
		auto *item = new QListWidgetItem(Describe(*s));
		item->setData(Qt::UserRole, QString::fromStdString(s->id));
		slotList_->addItem(item);
	}

	int conflicts = 0;
	for (const Overlap &o : schedule_.FindOverlaps()) {
		if (!o.nested) {
			conflicts++;
		}
	}
	warning_->setVisible(conflicts > 0);
	warning_->setText(T("Dock.OverlapWarning").arg(conflicts));

	RefreshDayView();
}

void StationDock::RefreshDayView()
{
	const QDate d = day_->date();
	const CivilDate date{d.year(), d.month(), d.day()};
	const auto midnight = ToLocalSeconds(date, 0);
	rundown_ = schedule_.BuildRundown(date);
	dayTable_->clearContents();
	dayTable_->setRowCount(static_cast<int>(rundown_.size()));
	highlightedRow_ = -1;
	int64_t scheduled = 0;
	for (int row = 0; row < static_cast<int>(rundown_.size()); ++row) {
		const auto &segment = rundown_[row];
		const auto duration = segment.endSeconds - segment.startSeconds;
		if (segment.occurrence)
			scheduled += duration;
		const auto title = segment.occurrence ? QString::fromStdString(segment.occurrence->slot.title)
						      : T("Rundown.Gap");
		const auto startText = HmFromSeconds(segment.startSeconds);
		const auto endText = segment.endSeconds == midnight + kSecondsPerDay ? QString("24:00")
										  : HmFromSeconds(segment.endSeconds);
		const QStringList values{startText, endText, title, DurationText(duration)};
		for (int col = 0; col < values.size(); ++col) {
			auto *item = new QTableWidgetItem(values[col]);
			item->setToolTip(values[col]);
			dayTable_->setItem(row, col, item);
		}
	}
	dayCoverage_->setText(T("Rundown.Coverage").arg(DurationText(scheduled),
							 DurationText(kSecondsPerDay - scheduled)));
	UpdateRundownHighlight(Now());
}

void StationDock::AddSlot(int weekday, int hour, bool oneOffOnSelectedDay)
{
	Slot s;
	s.id = schedule_.GenerateId();
	s.startMinute = std::clamp(hour, 0, kMinutesPerDay - 1);
	if (weekday >= 0) {
		s.weekdays = (uint8_t)(1u << weekday);
	}
	if (oneOffOnSelectedDay) {
		const QDate d = day_->date();
		s.date = CivilDate{d.year(), d.month(), d.day()};
	}

	SlotDialog dialog(s, this, settings_.mediaLibrary);
	if (dialog.exec() != QDialog::Accepted) {
		return;
	}
	schedule_.entries.push_back(dialog.Result());
	engine_.ForceRefresh();
	Persist();
	RefreshScheduleViews();
}

void StationDock::EditSlot(const std::string &id)
{
	const Slot *existing = schedule_.Find(id);
	if (!existing) {
		return;
	}

	SlotDialog dialog(*existing, this, settings_.mediaLibrary);
	if (dialog.exec() != QDialog::Accepted) {
		return;
	}
	for (Slot &s : schedule_.entries) {
		if (s.id == id) {
			s = dialog.Result();
		}
	}
	engine_.ForceRefresh();
	Persist();
	RefreshScheduleViews();
}

void StationDock::DeleteSlot(const std::string &id)
{
	const Slot *s = schedule_.Find(id);
	if (!s) {
		return;
	}
	if (QMessageBox::question(this, T("Dock.Delete"),
				  T("Dock.ConfirmDelete").arg(QString::fromStdString(s->title))) != QMessageBox::Yes) {
		return;
	}
	schedule_.Remove(id);
	engine_.ForceRefresh();
	Persist();
	RefreshScheduleViews();
}

void StationDock::SetAutomation(bool on)
{
	settings_.automationEnabled = on;
	engine_.SetEnabled(on);
	Persist();
	UpdateStatus();
}

void StationDock::TakeManual()
{
	const std::string name = takeList_->currentText().toStdString();
	if (name.empty()) {
		return;
	}
	QString error;
	if (!playout_.PlayScene(name, error)) {
		QMessageBox::warning(this, T("Dock.Take"), error);
		return;
	}
	engine_.EnterManual(schedule_, Now());
	onAirTitle_ = QString::fromStdString(name);
	UpdateStatus();
}

void StationDock::ResumeAutomatic()
{
	engine_.ResumeAutomatic();
	engine_.ForceRefresh();
	Tick();
}

void StationDock::Tick()
{
	if (!loaded_ || suspended_) {
		return;
	}

	const int64_t now = Now();

	auto playFallback = [this]() {
		QString error;
		if ((!settings_.fallbackScene.empty() || !settings_.fallbackUuid.empty()) && playout_.PlayScene(settings_.fallbackScene, error, settings_.fallbackUuid)) {
			onAirTitle_ = T("Status.Fallback");
		} else {
			if (!error.isEmpty()) {
				lastError_ = error;
			}
			QString emergencyError;
   if (playout_.PlayEmergency(emergencyError)) onAirTitle_ = T("Status.Emergency");
   else {
    lastError_ = emergencyError;
    onAirTitle_ = T("Status.Gap");
   }
		}
	};

	const SchedulerEngine::Decision decision = engine_.Tick(schedule_, now);
	if (decision.type == SchedulerEngine::Decision::Type::Play && decision.occurrence) {
		const Occurrence &o = *decision.occurrence;
		QString error;
		if (playout_.Play(o.slot, error, (now - o.startSeconds) * 1000)) {
			onAirTitle_ = QString::fromStdString(o.slot.title);
			lastError_.clear();
			blog(LOG_INFO, "[station-studio] On air: %s", o.slot.title.c_str());
		} else {
			lastError_ = error;
			blog(LOG_WARNING, "[station-studio] Failed to play '%s': %s", o.slot.title.c_str(),
			     error.toUtf8().constData());
			engine_.ReportFailure(o.Key(), now, true);
			playFallback();
		}
	} else if (decision.type == SchedulerEngine::Decision::Type::Fallback) {
		playFallback();
	}

	if (engine_.Enabled() && !engine_.Manual() && engine_.CurrentKey() && !engine_.CurrentKey()->empty()) {
		const PlayoutController::Health health = playout_.CurrentHealth();
		if (health != PlayoutController::Health::Ok) {
			const bool retry = health == PlayoutController::Health::Error;
			lastError_ = retry ? T("Error.MediaFailed") : T("Status.Ended");
			engine_.ReportFailure(*engine_.CurrentKey(), now, retry);
			/* Stop watching the failed media; otherwise, with no fallback
			   scene, the same failure is reported again on every tick. */
			playout_.Release();
			playFallback();
		}
	}

	RestoreOutputs();
	UpdateStatus();
}

void StationDock::UpdateStatus()
{
	automation_->setText(automation_->isChecked() ? T("Dock.AutomationOn") : T("Dock.AutomationOff"));
	automation_->setStyleSheet(automation_->isChecked() ? "background-color: #1b8a3a; color: white;" : QString());

	if (!engine_.Enabled()) {
		mode_->setText(T("Mode.Off"));
	} else if (engine_.Manual()) {
		mode_->setText(T("Mode.Manual"));
	} else {
		mode_->setText(T("Mode.Auto"));
	}
	resume_->setEnabled(engine_.Enabled() && engine_.Manual());

	OBSSourceAutoRelease actual = loaded_ ? obs_frontend_get_current_scene() : nullptr;
 QString actualName = actual ? QString::fromUtf8(obs_source_get_name(actual)) : QString();
 QString title = onAirTitle_;
 if (actual && (!engine_.Enabled() || engine_.Manual() || !PlayoutController::IsManagedScene(obs_source_get_name(actual)))) title = actualName;
 QString onAir = T("Status.OnAir").arg(title.isEmpty() ? QString::fromUtf8("\u2014") : title);
	if (!stateReadable_) onAir += "\n" + T("Error.LoadState");
	if (!lastError_.isEmpty()) {
		onAir += "\n" + T("Status.Error").arg(lastError_);
	}
	onAir_->setText(onAir);

	const auto now = Now();
	clock_->setText(QDateTime::currentDateTime().toString("HH:mm:ss"));
	const auto change = schedule_.NextChange(now);
	if (!change) {
		next_->setText(T("Status.NothingNext"));
	} else if (change->next) {
		next_->setText(T("Status.Next")
				       .arg(HmFromSeconds(change->atSeconds),
					    QString::fromStdString(change->next->slot.title)));
	} else {
		next_->setText(T("Status.NextGap").arg(HmFromSeconds(change->atSeconds)));
	}

	const auto active = schedule_.ActiveAt(now);
	const bool automatic = engine_.Enabled() && !engine_.Manual() && loaded_ && !suspended_;
	const bool showingScheduled = automatic && active && engine_.CurrentKey() &&
					       *engine_.CurrentKey() == active->Key() && lastError_.isEmpty();
	progress_->setVisible(showingScheduled);
	if (showingScheduled) {
		const auto duration = active->endSeconds - active->startSeconds;
		progress_->setValue(static_cast<int>(std::clamp<int64_t>((now - active->startSeconds) * 1000 / duration, 0, 1000)));
	}
	countdown_->setText(change && automatic ? T("Monitor.NextChange").arg(DurationText(change->atSeconds - now))
						: QString());
	countdown_->setVisible(!countdown_->text().isEmpty());

	if (loaded_) {
		if (previousOnAir_ != title) {
			previousOnAir_ = title;
			if (!title.isEmpty())
				RecordEvent(T("Status.OnAir").arg(title));
		}
		if (previousMode_ != mode_->text()) {
			previousMode_ = mode_->text();
			RecordEvent(previousMode_);
		}
		if (previousError_ != lastError_) {
			previousError_ = lastError_;
			RecordEvent(lastError_.isEmpty() ? T("Monitor.ErrorCleared") : T("Monitor.ErrorDetected"));
		}
	}
	UpdateMonitor();
	UpdateRundownHighlight(now);
}

void StationDock::RecordEvent(const QString &text)
{
	activityLog_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss") + "   " + text);
}

void StationDock::UpdateMonitor()
{
	const QStringList destinations{T("Monitor.Receiver"), T("Monitor.Web"), T("Monitor.YouTube"), T("Monitor.Facebook")};
	int running = 0;
	for (int i = 0; i < 4; ++i) {
		const auto target = static_cast<OutputsManager::Target>(i);
		const auto telemetry = outputs_.ReadTelemetry(target);
		const bool desired = settings_.restoreOutputs && (settings_.desiredOutputs & (1 << i));
		const QString state = telemetry.reconnecting ? T("Monitor.Reconnecting") :
			telemetry.active ? T("Outputs.Running") :
			desired ? T("Outputs.Recovering") :
			!outputs_.LastError(target).isEmpty() ? T("Monitor.Failed") : T("Outputs.Stopped");
		if (telemetry.active && !telemetry.reconnecting)
			++running;
		const QStringList values{destinations[i], state,
			QString::number(static_cast<double>(telemetry.bytes) / 1000000.0, 'f', 1) + " MB",
			QString::number(std::max(0, telemetry.droppedFrames))};
		for (int col = 0; col < values.size(); ++col) {
			auto *item = outputTable_->item(i, col);
			if (!item) {
				item = new QTableWidgetItem;
				outputTable_->setItem(i, col, item);
			}
			if (item->text() != values[col])
				item->setText(values[col]);
			item->setToolTip(values[col]);
		}
		if (loaded_ && previousOutputStates_[i] != state) {
			previousOutputStates_[i] = state;
			RecordEvent(destinations[i] + ": " + state);
		}
	}
	outputSummary_->setText(T("Monitor.OutputCount").arg(running).arg(4));
}

void StationDock::UpdateRundownHighlight(int64_t now)
{
	int current = -1;
	for (int i = 0; i < static_cast<int>(rundown_.size()); ++i) {
		if (rundown_[i].startSeconds <= now && now < rundown_[i].endSeconds) {
			current = i;
			break;
		}
	}
	if (highlightedRow_ == current)
		return;
	for (int row : {highlightedRow_, current}) {
		if (row < 0 || row >= dayTable_->rowCount())
			continue;
		for (int col = 0; col < dayTable_->columnCount(); ++col) {
			auto *item = dayTable_->item(row, col);
			if (item) {
				QFont font = item->font();
				font.setBold(row == current);
				item->setFont(font);
				item->setBackground(row == current ? QBrush(QColor(60, 130, 210, 45)) : QBrush());
			}
		}
	}
	highlightedRow_ = current;
}

void StationDock::OpenOutputsDialog()
{
	OutputsDialog dialog(settings_, outputs_, [this]() { Persist(); }, this);
	dialog.exec();
}

void StationDock::OnFinishedLoading()
{
	loaded_ = true;
	BindLegacyTargets();
	Persist();
	RefreshTakeList();
	engine_.ForceRefresh();
	Tick();
}

void StationDock::OnCollectionChanging()
{
	suspended_ = true;
	playout_.Release();
}

void StationDock::OnCollectionChanged()
{
	suspended_ = false;
	BindLegacyTargets();
	RefreshTakeList();
	engine_.ForceRefresh();
}

void StationDock::OnSceneListChanged()
{
 if (loaded_ && !suspended_) RefreshTakeList();
}

void StationDock::OnExit()
{
	timer_->stop();
	suspended_ = true;
	outputs_.StopAll();
	playout_.Release();
	Persist();
}

} // namespace station
