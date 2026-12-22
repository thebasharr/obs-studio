#include "station-dock.hpp"
#include "ui-common.hpp"
#include "outputs-dialog.hpp"
#include "slot-dialog.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QDateTime>
#include <QFileDialog>
#include <QFileInfo>
#include <QSignalBlocker>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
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
	root->setContentsMargins(6, 6, 6, 6);

	onAir_ = new QLabel;
	onAir_->setStyleSheet("font-size: 15px; font-weight: bold;");
	onAir_->setWordWrap(true);
	next_ = new QLabel;
	next_->setWordWrap(true);
	mode_ = new QLabel;
	warning_ = new QLabel;
	warning_->setWordWrap(true);
	warning_->setStyleSheet("color: #c0392b;");
	warning_->hide();
	root->addWidget(onAir_);
	root->addWidget(next_);
	root->addWidget(mode_);
	root->addWidget(warning_);

	automation_ = new QPushButton;
	automation_->setCheckable(true);
	automation_->setChecked(settings_.automationEnabled);
	root->addWidget(automation_);
	connect(automation_, &QPushButton::toggled, this, &StationDock::SetAutomation);

	auto *takeRow = new QHBoxLayout;
	takeList_ = new QComboBox;
	take_ = new QPushButton(T("Dock.Take"));
	takeRow->addWidget(takeList_, 1);
	takeRow->addWidget(take_);
	root->addLayout(takeRow);
	resume_ = new QPushButton(T("Dock.Resume"));
	root->addWidget(resume_);
	connect(take_, &QPushButton::clicked, this, &StationDock::TakeManual);
	connect(resume_, &QPushButton::clicked, this, &StationDock::ResumeAutomatic);

	auto *tabs = new QTabWidget;
	root->addWidget(tabs, 1);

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
	dayLayout->addWidget(day_);
	dayList_ = new QListWidget;
	dayLayout->addWidget(dayList_, 1);
	auto *addOneOff = new QPushButton(T("Dock.AddOneOff"));
	dayLayout->addWidget(addOneOff);
	tabs->addTab(dayPage, T("Tab.Day"));
	connect(day_, &QDateEdit::dateChanged, this, &StationDock::RefreshDayView);
	connect(addOneOff, &QPushButton::clicked, this, [this]() { AddSlot(-1, QTime::currentTime().hour() * 60, true); });
	connect(dayList_, &QListWidget::itemDoubleClicked, this,
		[this](QListWidgetItem *item) { EditSlot(item->data(Qt::UserRole).toString().toStdString()); });

	/* Central media catalog, references only (the files remain on disk). */
 auto *libraryPage = new QWidget;
 auto *libraryLayout = new QVBoxLayout(libraryPage);
 library_ = new QListWidget;
 libraryLayout->addWidget(library_);
 auto *libraryButtons = new QHBoxLayout;
 auto *importFiles = new QPushButton(T("Library.Import"));
 auto *removeFile = new QPushButton(T("Library.Remove"));
 auto *scheduleFile = new QPushButton(T("Library.Schedule"));
 libraryButtons->addWidget(importFiles);
 libraryButtons->addWidget(removeFile);
 libraryButtons->addWidget(scheduleFile);
 libraryLayout->addLayout(libraryButtons);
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
	dayList_->clear();
	for (const Occurrence &o : schedule_.OccurrencesOn(CivilDate{d.year(), d.month(), d.day()})) {
		auto *item = new QListWidgetItem(Describe(o.slot));
		item->setData(Qt::UserRole, QString::fromStdString(o.slot.id));
		dayList_->addItem(item);
	}
	if (dayList_->count() == 0) {
		dayList_->addItem(T("Dock.DayEmpty"));
	}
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

	const auto change = schedule_.NextChange(Now());
	if (!change) {
		next_->setText(T("Status.NothingNext"));
	} else if (change->next) {
		next_->setText(T("Status.Next")
				       .arg(HmFromSeconds(change->atSeconds),
					    QString::fromStdString(change->next->slot.title)));
	} else {
		next_->setText(T("Status.NextGap").arg(HmFromSeconds(change->atSeconds)));
	}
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
