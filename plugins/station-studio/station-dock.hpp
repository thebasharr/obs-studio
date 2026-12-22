#pragma once

#include "core/scheduler-engine.hpp"
#include "outputs-manager.hpp"
#include "playout-controller.hpp"
#include "station-state.hpp"

#include <QWidget>
#include <QElapsedTimer>

class QCheckBox;
class QComboBox;
class QDateEdit;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QListWidget;
class QPushButton;
class QTableWidget;
class QTimer;

namespace station {

class StationDock : public QWidget {
	Q_OBJECT

public:
	explicit StationDock(QWidget *parent = nullptr);
	~StationDock() override;

	void OnFinishedLoading();
	void OnCollectionChanging();
	void OnCollectionChanged();
	void OnSceneListChanged();
	void OnExit();

	void OpenOutputsDialog();

private:
	void BuildUi();
	void Tick();
	void UpdateStatus();
	void RefreshScheduleViews();
	void RefreshDayView();
	void RefreshTakeList();
	void Persist();
	void RestoreOutputs();
	void RefreshLibrary();
	void BindLegacyTargets();
	void UpdateMonitor();
	void UpdateRundownHighlight(int64_t now);
	void RecordEvent(const QString &text);
	void FilterLibrary();
	void ScheduleMediaSequence();

	void AddSlot(int weekday, int hour, bool oneOffOnSelectedDay);
	void EditSlot(const std::string &id);
	void DeleteSlot(const std::string &id);
	void TakeManual();
	void ResumeAutomatic();
	void SetAutomation(bool on);

	int64_t Now() const;

	Schedule schedule_;
	StationSettings settings_;
	SchedulerEngine engine_;
	PlayoutController playout_;
	OutputsManager outputs_;
	QString onAirTitle_;
	QString lastError_;
	bool loaded_ = false;
	bool stateReadable_ = true;
	bool suspended_ = false;
	QElapsedTimer outputRetry_;
	QListWidget *library_;
	int gridMinutes_ = 30;
	QString previousOnAir_;
	QString previousMode_;
	QString previousError_;
	QString previousOutputStates_[4];
	std::vector<Schedule::RundownSegment> rundown_;
	int highlightedRow_ = -1;

	QTimer *timer_;
	QLabel *onAir_;
	QLabel *next_;
	QLabel *mode_;
	QLabel *warning_;
	QPushButton *automation_;
	QComboBox *takeList_;
	QPushButton *take_;
	QPushButton *resume_;
	QTableWidget *week_;
	QListWidget *slotList_;
	QDateEdit *day_;
	QTableWidget *dayTable_;
	QLabel *dayCoverage_;
	QLabel *clock_;
	QLabel *countdown_;
	QProgressBar *progress_;
	QLabel *outputSummary_;
	QTableWidget *outputTable_;
	QPlainTextEdit *activityLog_;
	QLineEdit *librarySearch_;
	QComboBox *fallback_;
	QCheckBox *releaseManual_;
	QCheckBox *radioMonitoring_;
};

} // namespace station
