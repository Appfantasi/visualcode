// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>

#include "Feature.h"
#include "FeatureProviderInterface.h"

class QDialog;
class QComboBox;
class QTextBrowser;
class QTextEdit;

class TextMessageFeaturePlugin : public QObject, FeatureProviderInterface, PluginInterface
{
	Q_OBJECT
	Q_PLUGIN_METADATA(IID "io.veyon.Veyon.Plugins.TextMessage")
	Q_INTERFACES(PluginInterface FeatureProviderInterface)
public:
	enum class Argument {
		Text,
		Icon,
		Title,
		ChatId,
		MessageId,
		Sender,
		SenderName,
		Recipient,
		Recipients,
		Paused,
		Allowed
	};
	Q_ENUM(Argument)

	explicit TextMessageFeaturePlugin(QObject* parent = nullptr);
	~TextMessageFeaturePlugin() override = default;

	Plugin::Uid uid() const override
	{
		return Plugin::Uid{QStringLiteral("8ae6668b-9c12-4b29-9bfc-ff89f6604164")};
	}

	QVersionNumber version() const override
	{
		return QVersionNumber(1, 2);
	}

	QString name() const override
	{
		return QStringLiteral("TextMessage");
	}

	QString description() const override
	{
		return tr("Send messages and chat with users");
	}

	QString vendor() const override
	{
		return QStringLiteral("Veyon Community");
	}

	QString copyright() const override
	{
		return QStringLiteral("Tobias Junghans");
	}

	const FeatureList& featureList() const override;

	QStringList sensitiveArguments(Feature::Uid featureUid) const override;

	bool controlFeature(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
						const ComputerControlInterfaceList& computerControlInterfaces) override;

	bool startFeature(VeyonMasterInterface& master, const Feature& feature,
					  const ComputerControlInterfaceList& computerControlInterfaces) override;

	bool handleFeatureMessage(VeyonServerInterface& server,
							  const MessageContext& messageContext,
							  const FeatureMessage& message) override;

	bool handleFeatureMessage(ComputerControlInterface::Pointer computerControlInterface,
							  const FeatureMessage& message) override;

	bool handleFeatureMessageFromWorker(VeyonServerInterface& server, const FeatureMessage& message) override;

	bool handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message) override;

private:
	enum class FeatureCommand {
		ShowTextMessage
	};

	enum class ChatCommand {
		OpenConversation,
		DeliverMessage,
		StudentMessage,
		MessageAccepted,
		MessageDelivered,
		MessageRead,
		SetPolicy
	};

	struct ChatSession
	{
		QPointer<QDialog> dialog;
		QPointer<QComboBox> recipientSelector;
		QPointer<QTextBrowser> history;
		QPointer<QTextEdit> input;
		ComputerControlInterfaceList participants;
		QHash<QString, QString> participantNames;
		QHash<QString, bool> allowedPairs;
		QHash<QString, QString> messageSenders;
		QSet<QString> receivedMessageIds;
		QHash<QString, QSet<QString>> unreadMessages;
		QHash<QString, QList<FeatureMessage>> pendingMessages;
		QStringList historyEntries;
	};

	void openChat(VeyonMasterInterface& master, const ComputerControlInterfaceList& participants);
	void sendChatMessage(const QString& chatId);
	void sendToParticipant(const QString& chatId, const QString& participantId, const FeatureMessage& message);
	void updateChatPolicy();
	void appendToChat(const QString& chatId, const QString& sender, const QString& text);
	void persistPendingDeliveries(const QString& chatId, const QString& participantId,
								  const QList<FeatureMessage>& messages);
	void sendUnreadReadReceipts(VeyonWorkerInterface& worker, const QString& chatId);
	QString participantId(const ComputerControlInterface::Pointer& computerControlInterface) const;
	static QString pairKey(const QString& first, const QString& second);

	const Feature m_textMessageFeature;
	const Feature m_chatFeature;
	const FeatureList m_features;

	QHash<QString, ChatSession> m_chatSessions;
	QHash<QString, MessageContext> m_serverChatContexts;
	QHash<QString, QList<FeatureMessage>> m_pendingServerMessages;
	QHash<QString, QPointer<QDialog>> m_workerChatDialogs;
	QHash<QString, QPointer<QComboBox>> m_workerChatRecipients;
	QHash<QString, QPointer<QTextBrowser>> m_workerChatHistories;
	QHash<QString, QPointer<QTextEdit>> m_workerChatInputs;
	QHash<QString, bool> m_workerChatPaused;
	QHash<QString, QSet<QString>> m_workerUnreadMessages;
	QSet<QString> m_workerSeenMessages;
	QTimer m_chatResumeTimer{this};
	bool m_chatPaused{false};
};
