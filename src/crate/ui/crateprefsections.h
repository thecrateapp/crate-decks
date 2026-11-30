#pragma once

#include <QFrame>
#include <QString>
#include <array>

class QButtonGroup;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QVBoxLayout;

namespace crate {

class CratePreferences;
class LevelGauge;
class SystemCheckView;

namespace system {
class PowerHelper;
class SystemCheck;
} // namespace system

/// A section of the Crate page (decks.css .psec): a 1 px rule, a MonoLabel
/// in the accent tone and its rows, without a box.
class PrefsSection : public QFrame {
    Q_OBJECT
  public:
    PrefsSection(const QString& title, QWidget* pParent);

    QVBoxLayout* rows() const {
        return m_pRows;
    }
    /// A row with a title, a hint in mono under it and a switch on the right
    /// (decks.css .trow); returns the switch.
    QCheckBox* addToggle(const QString& title, const QString& hint);

  private:
    QVBoxLayout* m_pRows;
};

/// The cache section of the Crate page, laid out as the GU1 mockups show it
/// (level ring, use, size limit, location, prewarm and progressive play),
/// with the Auto DJ prefetch under the location (F4.C-PR4). Prewarm is plan
/// F5 and progressive playback F4b: their rows stay hidden until then.
class CacheSection : public PrefsSection {
    Q_OBJECT
  public:
    explicit CacheSection(QWidget* pParent);

    /// What the cache holds: `usedBytes` of `limitBytes`, `tracks` tracks,
    /// `downloading` of them on their way.
    void setUsage(qint64 usedBytes, qint64 limitBytes, int tracks, int downloading);
    /// The directory of the cache, and whether it takes effect only at the
    /// next start.
    void setLocation(const QString& path, bool atNextStart = false);
    /// The size limit's slider starts at `bytes`.
    void setMinimumLimit(qint64 bytes);

    QSlider* limit() const {
        return m_pLimit;
    }
    QLineEdit* location() const {
        return m_pLocation;
    }
    QLabel* locationHint() const {
        return m_pLocationHint;
    }
    QPushButton* chooseLocation() const {
        return m_pChoose;
    }
    QPushButton* clear() const {
        return m_pClear;
    }
    QCheckBox* prefetchAutoDj() const {
        return m_pPrefetch;
    }
    QCheckBox* prewarm() const {
        return m_pPrewarm;
    }
    QCheckBox* progressivePlayback() const {
        return m_pProgressive;
    }
    /// The chips of the seconds ahead progressive playback needs, by their
    /// number of seconds (their id).
    QButtonGroup* secondsAhead() const {
        return m_pSecondsAhead;
    }
    static constexpr std::array<int, 4> kSecondsAheadChoices{5, 10, 20, 30};
    /// Checks the chip of `seconds`; none if no chip offers them.
    void showSecondsAhead(int seconds);

  signals:
    /// The user let go of the size limit at `limitBytes`.
    void limitChosen(qint64 limitBytes);
    /// The user picked the seconds ahead of progressive playback.
    void secondsAheadChosen(int seconds);

  private:
    LevelGauge* m_pGauge;
    QLabel* m_pUsage;
    QLabel* m_pOf;
    QLabel* m_pCaption;
    QSlider* m_pLimit;
    QLabel* m_pLimitValue;
    QLineEdit* m_pLocation;
    QLabel* m_pLocationHint;
    QPushButton* m_pChoose;
    QPushButton* m_pClear;
    QCheckBox* m_pPrefetch;
    QCheckBox* m_pPrewarm;
    QCheckBox* m_pProgressive;
    QButtonGroup* m_pSecondsAhead;
};

/// What of Crate's analysis replaces the local one (plan F4.C-PR2 and
/// F4.C-PR4): the key, and the gain from Crate's loudness. Crate's beat grid
/// waits for the S8 analyzer and has no switch yet.
class AnalysisSection : public PrefsSection {
    Q_OBJECT
  public:
    explicit AnalysisSection(QWidget* pParent);

    QCheckBox* keyFromCrate() const {
        return m_pKey;
    }
    QCheckBox* gainFromLufs() const {
        return m_pGain;
    }

  private:
    QCheckBox* m_pKey;
    QCheckBox* m_pGain;
};

/// The stems section of the Crate page (Smart Mix Stems, plan ST5.PR2):
/// where Decks separates and with which model, and whether it does while a
/// deck plays (STEM-D7). Not in the GU1 mockups: it follows the switches of
/// Crate analysis.
class StemsSection : public PrefsSection {
    Q_OBJECT
  public:
    explicit StemsSection(QWidget* pParent);

    QCheckBox* useGpu() const {
        return m_pGpu;
    }
    QCheckBox* fineTunedModel() const {
        return m_pFineTuned;
    }
    QCheckBox* separateWhilePlaying() const {
        return m_pWhilePlaying;
    }

  private:
    QCheckBox* m_pGpu;
    QCheckBox* m_pFineTuned;
    QCheckBox* m_pWhilePlaying;
};

/// The Auto DJ and Smart Mix section of the Crate page, as the GU1 mockups
/// show it: the Auto DJ transition (Crate Smart Mix, full intro and outro,
/// fade at the outro) and the Smart Mix switches, with keylock during Smart
/// Mix (F6.C-PR3). Under the Auto DJ transition, the assistant's transition
/// length in the same chips (CratePreferences::
/// smartMixAssistTransitionSeconds()). The rows of later plans (the Auto DJ
/// transition chips, the assistant following the master deck, bass swap,
/// long beatmatch and AI assisted mixing) stay hidden until their plan
/// connects them.
class SmartMixSection : public PrefsSection {
    Q_OBJECT
  public:
    /// The assistant's transition lengths offered, in seconds, within
    /// CratePreferences' bounds.
    static constexpr std::array<int, 5> kAssistTransitionChoices{4, 6, 8, 10, 12};

    explicit SmartMixSection(QWidget* pParent);

    QPushButton* smartMix() const {
        return m_pSmartMix;
    }
    QCheckBox* keylock() const {
        return m_pKeylock;
    }
    /// The assistant's transition chips; each one's id is its seconds.
    QButtonGroup* assistTransition() const {
        return m_pAssistTransition;
    }
    /// Checks the chip of `seconds`, or none if no chip offers it.
    void showAssistTransition(int seconds);

  signals:
    /// The DJ picked the chip of `seconds`.
    void assistTransitionChosen(int seconds);

  private:
    QPushButton* m_pSmartMix;
    QCheckBox* m_pKeylock;
    QButtonGroup* m_pAssistTransition;
};

/// "This computer" (hybrid laptop plan §2 and §3): drawing with the discrete
/// GPU, offered only where there is one (or where it is already on), the
/// daily check for a new release (plan F9.PR4), and the system check, run
/// again from here with its results under the button.
class SystemSection : public PrefsSection {
    Q_OBJECT
  public:
    SystemSection(system::SystemCheck* pCheck,
            CratePreferences* pPreferences,
            system::PowerHelper* pPowerHelper,
            QWidget* pParent);

    /// Shows the discrete GPU switch, or hides it.
    void setDiscreteGpuOffered(bool offered);

    QCheckBox* discreteGpu() const {
        return m_pDiscreteGpu;
    }
    /// The daily check for a new release (plan F9.PR4).
    QCheckBox* checkForUpdates() const {
        return m_pCheckForUpdates;
    }
    QPushButton* runCheck() const {
        return m_pRun;
    }
    SystemCheckView* checkView() const {
        return m_pView;
    }

  private:
    QCheckBox* m_pDiscreteGpu;
    QCheckBox* m_pCheckForUpdates;
    QPushButton* m_pRun;
    SystemCheckView* m_pView;
};

/// "18.4" and "of 40 GB": the cache's use in gigabytes, one decimal, and
/// its limit, as the mockups write them.
QString cacheUsageNumber(qint64 usedBytes);
QString cacheLimitText(qint64 limitBytes);

} // namespace crate
