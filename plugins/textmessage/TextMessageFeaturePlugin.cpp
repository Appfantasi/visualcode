// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>

#include <QApplication>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextDocumentFragment>
#include <QTextBrowser>
#include <QTextEdit>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QUuid>

#include "ComputerControlInterface.h"
#include "FeatureWorkerManager.h"
#include "PlatformCoreFunctions.h"
#include "PlatformUserFunctions.h"
#include "TextMessageDialog.h"
#include "TextMessageFeaturePlugin.h"
#include "TextMessageSanitizer.h"
#include "VeyonCore.h"
#include "VeyonMasterInterface.h"
#include "VeyonServerInterface.h"
#include "VeyonWorkerInterface.h"


namespace {

constexpr int MaxChatMessageLength = 4096;
constexpr int MaxChatHistoryEntries = 500;
constexpr int MaxQueuedChatMessages = 256;
constexpr int MaxTrackedServerChats = 1024;
constexpr int MaxTotalServerQueuedMessages = 4096;

QString chatHistoryKey(const QString& chatId)
{
	return QStringLiteral("TextMessage/ChatHistory/%1").arg(chatId);
}

QString chatPendingKey(const QString& chatId)
{
	return QStringLiteral("TextMessage/ChatPending/%1").arg(chatId);
}

QString chatSeenKey(const QString& chatId)
{
	return QStringLiteral("TextMessage/ChatSeen/%1").arg(chatId);
}

QString chatReadKey(const QString& chatId)
{
	return QStringLiteral("TextMessage/ChatRead/%1").arg(chatId);
}

QString chatMessageIdentity(const QString& senderId, const QString& messageId)
{
	return senderId + QChar(0x1f) + messageId;
}

QString chatReceivedKey(const QString& chatId)
{
	return QStringLiteral("TextMessage/ChatReceived/%1").arg(chatId);
}

QString chatDeliveryPendingKey(const QString& chatId, const QString& recipientId)
{
	const auto recipientKey = QString::fromLatin1(
		QCryptographicHash::hash(recipientId.toUtf8(), QCryptographicHash::Sha256).toHex());
	return QStringLiteral("TextMessage/ChatDeliveryPending/%1/%2").arg(chatId, recipientKey);
}

QString chatMessageSenderKey(const QString& chatId, const QString& messageIdentity)
{
	const auto identityKey = QString::fromLatin1(
		QCryptographicHash::hash(messageIdentity.toUtf8(), QCryptographicHash::Sha256).toHex());
	return QStringLiteral("TextMessage/ChatSenders/%1/%2").arg(chatId, identityKey);
}

QString escapedChatEntry(const QString& sender, const QString& text)
{
	return QStringLiteral("<b>%1</b> <span style=\"color: gray\">%2</span><br>%3")
		.arg(sender.toHtmlEscaped())
		.arg(QDateTime::currentDateTime().toString(Qt::ISODate).toHtmlEscaped())
		.arg(text.toHtmlEscaped());
}

}


TextMessageFeaturePlugin::TextMessageFeaturePlugin(QObject* parent) :
	QObject(parent),
	m_textMessageFeature(Feature(QStringLiteral("TextMessage"),
								 Feature::Flag::Action | Feature::Flag::AllComponents,
								 Feature::Uid("e75ae9c8-ac17-4d00-8f0d-019348346208"),
								 Feature::Uid(),
								 tr("Text message"), {},
								 tr("Use this function to send a text message to all "
									"users e.g. to assign them new tasks."),
								 QStringLiteral(":/textmessage/dialog-information.png"))),
	m_chatFeature(Feature(QStringLiteral("Chat"),
						  Feature::Flag::Action | Feature::Flag::AllComponents,
						  Feature::Uid("580d7286-e531-4a2d-b75c-fc20e4ddf68b"),
						  Feature::Uid(),
						  tr("Chat"), {},
						  tr("Open a private or group chat with selected users."),
						  QStringLiteral(":/textmessage/dialog-information.png"))),
	m_features({m_textMessageFeature, m_chatFeature})
{
	connect(&m_chatResumeTimer, &QTimer::timeout, this, [this]() {
		m_chatPaused = false;
		updateChatPolicy();
		for (auto it = m_chatSessions.begin(); it != m_chatSessions.end(); ++it)
		{
			if (it->dialog)
			{
				if (auto pauseCheckBox = it->dialog->findChild<QCheckBox*>(QStringLiteral("chatPauseCheckBox")))
				{
					pauseCheckBox->setChecked(false);
				}
			}
		}
	});
}



const FeatureList& TextMessageFeaturePlugin::featureList() const
{
	return m_features;
}



QStringList TextMessageFeaturePlugin::sensitiveArguments(Feature::Uid featureUid) const
{
	if (featureUid == m_textMessageFeature.uid())
	{
		return sensitiveArgumentKeys({Argument::Text, Argument::Title});
	}
	if (featureUid == m_chatFeature.uid())
	{
		return sensitiveArgumentKeys({Argument::Text, Argument::Sender, Argument::SenderName,
									  Argument::Recipient, Argument::Recipients});
	}
	return {};
}



QString TextMessageFeaturePlugin::participantId(
	const ComputerControlInterface::Pointer& computerControlInterface) const
{
	return computerControlInterface ? computerControlInterface->computer().hostAddress().toString() : QString{};
}



QString TextMessageFeaturePlugin::pairKey(const QString& first, const QString& second)
{
	QStringList participants{first, second};
	participants.sort();

	return QString::fromLatin1(
		QCryptographicHash::hash(participants.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex());
}



bool TextMessageFeaturePlugin::controlFeature(Feature::Uid featureUid,
											  Operation operation,
											  const QVariantMap& arguments,
											  const ComputerControlInterfaceList& computerControlInterfaces)
{
	if (operation != Operation::Start)
	{
		return false;
	}

	if (featureUid == m_textMessageFeature.uid())
	{
		const auto text = arguments.value(argToString(Argument::Text)).toString();
		const auto icon = arguments.value(argToString(Argument::Icon)).toInt();
		const auto title = arguments.value(argToString(Argument::Title)).toString();

		sendFeatureMessage(FeatureMessage{featureUid, FeatureCommand::ShowTextMessage}
							   .addArgument(Argument::Text, text)
							   .addArgument(Argument::Icon, icon)
							   .addArgument(Argument::Title, title),
						   computerControlInterfaces);

		return true;
	}

	if (featureUid == m_chatFeature.uid())
	{
		auto master = qobject_cast<VeyonMasterInterface*>(parent());
		if (master)
		{
			openChat(*master, computerControlInterfaces);
			return true;
		}
		return false;
	}

	return false;
}



bool TextMessageFeaturePlugin::startFeature(VeyonMasterInterface& master,
										   const Feature& feature,
										   const ComputerControlInterfaceList& computerControlInterfaces)
{
	if (feature.uid() == m_chatFeature.uid())
	{
		openChat(master, computerControlInterfaces);
		return true;
	}

	if (feature.uid() != m_textMessageFeature.uid())
	{
		return false;
	}

	QString textMessage;
	QString messageTitle;

	TextMessageDialog(textMessage, messageTitle, master.mainWindow()).exec();

	if (textMessage.isEmpty() == false)
	{
		controlFeature(m_textMessageFeature.uid(), Operation::Start,
					   {{argToString(Argument::Text), textMessage},
						{argToString(Argument::Icon), QMessageBox::Information},
						{argToString(Argument::Title), messageTitle}},
					   computerControlInterfaces);
	}

	return true;
}



void TextMessageFeaturePlugin::openChat(VeyonMasterInterface& master,
										const ComputerControlInterfaceList& participants)
{
	ComputerControlInterfaceList validParticipants;
	QStringList participantIds;
	for (const auto& participant : participants)
	{
		const auto id = participantId(participant);
		if (id.isEmpty() == false && participantIds.contains(id) == false)
		{
			participantIds.append(id);
			validParticipants.append(participant);
		}
	}

	if (validParticipants.isEmpty())
	{
		QMessageBox::information(master.mainWindow(), tr("Chat"), tr("Select at least one computer to start a chat."));
		return;
	}

	participantIds.sort();
	const auto groupKey = QString::fromLatin1(
		QCryptographicHash::hash(participantIds.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex());
	auto chatId = QSettings().value(QStringLiteral("TextMessage/ChatGroups/%1").arg(groupKey)).toString();
	if (chatId.isEmpty())
	{
		chatId = QUuid::createUuid().toString(QUuid::WithoutBraces);
		QSettings().setValue(QStringLiteral("TextMessage/ChatGroups/%1").arg(groupKey), chatId);
	}

	if (m_chatSessions.contains(chatId) && m_chatSessions[chatId].dialog)
	{
		m_chatSessions[chatId].dialog->show();
		m_chatSessions[chatId].dialog->raise();
		m_chatSessions[chatId].dialog->activateWindow();
		return;
	}

	ChatSession session;
	session.participants = validParticipants;
	const auto settingsHistory = QSettings().value(chatHistoryKey(chatId)).toStringList();
	session.historyEntries = settingsHistory;
	QStringList participantNames;
	for (const auto& participant : validParticipants)
	{
		auto name = participant->userFullName();
		if (name.isEmpty())
		{
			name = participant->computerName();
		}
		session.participantNames.insert(participantId(participant), name);
		participantNames.append(name);
	}

	QSettings settings;
	const auto receivedIds = settings.value(chatReceivedKey(chatId)).toStringList();
	for (const auto& messageId : receivedIds)
	{
		session.receivedMessageIds.insert(messageId);
	}
	for (int first = 0; first < validParticipants.size(); ++first)
	{
		for (int second = first + 1; second < validParticipants.size(); ++second)
		{
			const auto key = pairKey(participantId(validParticipants[first]), participantId(validParticipants[second]));
			const auto allowed = settings.value(QStringLiteral("TextMessage/ChatPermissions/%1").arg(key), false).toBool();
			session.allowedPairs.insert(key, allowed);
		}
	}
	for (const auto& participant : validParticipants)
	{
		const auto id = participantId(participant);
		const auto persistedPending = settings.value(chatDeliveryPendingKey(chatId, id)).toList();
		for (const auto& pendingItem : persistedPending)
		{
			const auto fields = pendingItem.toMap();
			const auto messageId = fields.value(QStringLiteral("id")).toString();
			auto pendingMessage = FeatureMessage{m_chatFeature.uid(), ChatCommand::DeliverMessage}
									  .addArgument(Argument::ChatId, chatId)
									  .addArgument(Argument::MessageId, messageId)
									  .addArgument(Argument::Sender, fields.value(QStringLiteral("sender")))
									  .addArgument(Argument::Recipient, fields.value(QStringLiteral("recipient")))
									  .addArgument(Argument::SenderName, fields.value(QStringLiteral("senderName")))
									  .addArgument(Argument::Text, fields.value(QStringLiteral("text")));
			session.pendingMessages[id].append(pendingMessage);
			const auto senderId = fields.value(QStringLiteral("sender")).toString();
			session.messageSenders.insert(chatMessageIdentity(senderId, messageId), senderId);
		}
	}

	auto dialog = new QDialog(master.mainWindow());
	dialog->setWindowTitle(tr("Chat with selected users"));
	dialog->resize(720, 600);

	auto layout = new QVBoxLayout(dialog);
	auto participantsLabel = new QLabel(tr("Participants: %1").arg(participantNames.join(QStringLiteral(", "))), dialog);
	participantsLabel->setWordWrap(true);
	layout->addWidget(participantsLabel);

	if (validParticipants.size() > 1)
	{
		layout->addWidget(new QLabel(tr("Student-to-student permissions (disabled by default):"), dialog));
		auto permissions = new QTableWidget(validParticipants.size() * (validParticipants.size() - 1) / 2, 3, dialog);
		permissions->setHorizontalHeaderLabels({tr("Student"), tr("Student"), tr("Allow chat")});
		permissions->horizontalHeader()->setStretchLastSection(true);
		permissions->setEditTriggers(QAbstractItemView::NoEditTriggers);
		permissions->setSelectionMode(QAbstractItemView::NoSelection);

		int row = 0;
		for (int first = 0; first < validParticipants.size(); ++first)
		{
			for (int second = first + 1; second < validParticipants.size(); ++second)
			{
				const auto firstId = participantId(validParticipants[first]);
				const auto secondId = participantId(validParticipants[second]);
				const auto key = pairKey(firstId, secondId);
				permissions->setItem(row, 0, new QTableWidgetItem(session.participantNames.value(firstId)));
				permissions->setItem(row, 1, new QTableWidgetItem(session.participantNames.value(secondId)));

				auto allowed = new QTableWidgetItem;
				allowed->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
				allowed->setCheckState(session.allowedPairs.value(key) ? Qt::Checked : Qt::Unchecked);
				allowed->setData(Qt::UserRole, key);
				permissions->setItem(row, 2, allowed);
				++row;
			}
		}

		connect(permissions, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
			if (item == nullptr || item->column() != 2)
			{
				return;
			}
			const auto key = item->data(Qt::UserRole).toString();
			const auto allowed = item->checkState() == Qt::Checked;
			QSettings().setValue(QStringLiteral("TextMessage/ChatPermissions/%1").arg(key), allowed);
			for (auto it = m_chatSessions.begin(); it != m_chatSessions.end(); ++it)
			{
				if (it->allowedPairs.contains(key))
				{
					it->allowedPairs[key] = allowed;
					if (allowed == false)
					{
						for (auto pendingIt = it->pendingMessages.begin(); pendingIt != it->pendingMessages.end(); ++pendingIt)
						{
							auto& pending = pendingIt.value();
							pending.erase(std::remove_if(pending.begin(), pending.end(), [&key](const FeatureMessage& queued) {
								if (queued.command<ChatCommand>() != ChatCommand::DeliverMessage ||
									queued.argument(Argument::Sender).toString() == QLatin1String("teacher"))
								{
									return false;
								}
								return pairKey(queued.argument(Argument::Sender).toString(),
											   queued.argument(Argument::Recipient).toString()) == key;
							}), pending.end());
							persistPendingDeliveries(it.key(), pendingIt.key(), pending);
						}
					}
				}
			}
			updateChatPolicy();
		});
		layout->addWidget(permissions);
	}

	auto recipientSelector = new QComboBox(dialog);
	recipientSelector->addItem(tr("All selected students"), QStringLiteral("all"));
	for (const auto& participant : validParticipants)
	{
		const auto id = participantId(participant);
		recipientSelector->addItem(session.participantNames.value(id), id);
	}
	layout->addWidget(new QLabel(tr("Send to:"), dialog));
	layout->addWidget(recipientSelector);

	auto pauseLayout = new QHBoxLayout;
	auto pauseCheckBox = new QCheckBox(tr("Suspend all chats temporarily"), dialog);
	pauseCheckBox->setObjectName(QStringLiteral("chatPauseCheckBox"));
	auto pauseDuration = new QSpinBox(dialog);
	pauseDuration->setRange(0, 1440);
	pauseDuration->setValue(10);
	pauseDuration->setSuffix(tr(" min (0 = until resumed)"));
	pauseDuration->setToolTip(tr("Set to 0 to keep chats suspended until manually resumed."));
	pauseCheckBox->setChecked(m_chatPaused);
	pauseLayout->addWidget(pauseCheckBox);
	pauseLayout->addWidget(new QLabel(tr("Duration:"), dialog));
	pauseLayout->addWidget(pauseDuration);
	pauseLayout->addStretch();
	layout->addLayout(pauseLayout);

	auto history = new QTextBrowser(dialog);
	history->setOpenLinks(false);
	history->setHtml(session.historyEntries.join(QStringLiteral("<br>")));
	layout->addWidget(history, 1);

	auto input = new QTextEdit(dialog);
	input->setPlaceholderText(tr("Type a message..."));
	input->setMaximumHeight(90);
	layout->addWidget(input);

	auto sendButton = new QPushButton(tr("Send"), dialog);
	sendButton->setObjectName(QStringLiteral("chatSendButton"));
	layout->addWidget(sendButton);

	session.dialog = dialog;
	session.recipientSelector = recipientSelector;
	session.history = history;
	session.input = input;
	m_chatSessions.insert(chatId, session);

	connect(qApp, &QApplication::focusChanged, dialog, [this, chatId, dialog](QWidget*, QWidget*) {
		if (dialog->isActiveWindow() == false)
		{
			return;
		}
		auto sessionIt = m_chatSessions.find(chatId);
		if (sessionIt == m_chatSessions.end())
		{
			return;
		}
		for (auto it = sessionIt->unreadMessages.begin(); it != sessionIt->unreadMessages.end(); ++it)
		{
			const auto senderId = it.key();
			for (const auto& messageId : it.value())
			{
				sendToParticipant(chatId, senderId,
								  FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageRead}
									  .addArgument(Argument::ChatId, chatId)
									  .addArgument(Argument::MessageId, messageId)
									  .addArgument(Argument::SenderName, tr("Teacher")));
			}
		}
		sessionIt->unreadMessages.clear();
	});

	connect(sendButton, &QPushButton::clicked, this, [this, chatId]() { sendChatMessage(chatId); });
	connect(input, &QTextEdit::textChanged, this, [input, sendButton, this]() {
		sendButton->setEnabled(input->toPlainText().trimmed().isEmpty() == false && m_chatPaused == false);
	});
	sendButton->setEnabled(false);

	connect(pauseCheckBox, &QCheckBox::toggled, this, [this, pauseDuration](bool paused) {
		m_chatResumeTimer.stop();
		m_chatPaused = paused;
		if (paused && pauseDuration->value() > 0)
		{
			m_chatResumeTimer.start(pauseDuration->value() * 60 * 1000);
		}
		updateChatPolicy();
	});
	connect(pauseDuration, qOverload<int>(&QSpinBox::valueChanged), this,
			[this, pauseCheckBox](int minutes) {
		if (pauseCheckBox->isChecked())
		{
			m_chatResumeTimer.stop();
			if (minutes > 0)
			{
				m_chatResumeTimer.start(minutes * 60 * 1000);
			}
		}
	});

	for (const auto& participant : validParticipants)
	{
		const auto id = participantId(participant);
		connect(participant.data(), &ComputerControlInterface::stateChanged, dialog,
				[this, chatId, id, participant]() {
			if (participant->state() != ComputerControlInterface::State::Connected)
			{
				return;
			}

			sendToParticipant(chatId, id,
							  FeatureMessage{m_chatFeature.uid(), ChatCommand::OpenConversation}
								  .addArgument(Argument::ChatId, chatId));
			updateChatPolicy();
			auto sessionIt = m_chatSessions.find(chatId);
			if (sessionIt == m_chatSessions.end())
			{
				return;
			}
			const auto pending = sessionIt->pendingMessages.value(id);
			QList<FeatureMessage> retained;
			for (const auto& message : pending)
			{
				const auto command = message.command<ChatCommand>();
				if (command != ChatCommand::OpenConversation && command != ChatCommand::SetPolicy)
				{
					if (message.command<ChatCommand>() == ChatCommand::DeliverMessage)
					{
						retained.append(message);
					}
					if (command != ChatCommand::DeliverMessage || m_chatPaused == false)
					{
						participant->sendFeatureMessage(message);
					}
				}
			}
			sessionIt->pendingMessages.insert(id, retained);
		});

		sendToParticipant(chatId, id,
						  FeatureMessage{m_chatFeature.uid(), ChatCommand::OpenConversation}
							  .addArgument(Argument::ChatId, chatId));
		if (participant->state() == ComputerControlInterface::State::Connected)
		{
			auto sessionIt = m_chatSessions.find(chatId);
			if (sessionIt != m_chatSessions.end())
			{
				for (const auto& pendingMessage : sessionIt->pendingMessages.value(id))
				{
					if (pendingMessage.command<ChatCommand>() != ChatCommand::OpenConversation &&
						(pendingMessage.command<ChatCommand>() != ChatCommand::DeliverMessage || m_chatPaused == false))
					{
						participant->sendFeatureMessage(pendingMessage);
					}
				}
			}
		}
	}

	updateChatPolicy();
	dialog->show();
}



void TextMessageFeaturePlugin::sendToParticipant(const QString& chatId,
												 const QString& targetId,
												 const FeatureMessage& message)
{
	auto sessionIt = m_chatSessions.find(chatId);
	if (sessionIt == m_chatSessions.end())
	{
		return;
	}

	for (const auto& participant : sessionIt->participants)
	{
		if (participantId(participant) != targetId)
		{
			continue;
		}

		if (message.command<ChatCommand>() == ChatCommand::DeliverMessage)
		{
			const auto messageId = message.argument(Argument::MessageId).toString();
			const auto messageIdentity = chatMessageIdentity(message.argument(Argument::Sender).toString(), messageId);
			auto& pending = sessionIt->pendingMessages[targetId];
			const auto alreadyQueued = std::any_of(pending.cbegin(), pending.cend(), [&messageIdentity](const FeatureMessage& queued) {
				return queued.command<ChatCommand>() == ChatCommand::DeliverMessage &&
					   chatMessageIdentity(queued.argument(Argument::Sender).toString(),
										   queued.argument(Argument::MessageId).toString()) == messageIdentity;
			});
			if (alreadyQueued == false)
			{
				if (pending.size() >= MaxQueuedChatMessages)
				{
					vWarning() << "chat queue is full for" << targetId << "conversation" << chatId;
					return;
				}
				pending.append(message);
				persistPendingDeliveries(chatId, targetId, pending);
			}
		}

		if (message.command<ChatCommand>() == ChatCommand::DeliverMessage && m_chatPaused)
		{
			return;
		}

		if (participant->state() == ComputerControlInterface::State::Connected)
		{
			participant->sendFeatureMessage(message);
		}
		else if (message.command<ChatCommand>() != ChatCommand::DeliverMessage)
		{
			auto& pending = sessionIt->pendingMessages[targetId];
			const auto command = message.command<ChatCommand>();
			if (command == ChatCommand::OpenConversation || command == ChatCommand::SetPolicy)
			{
				const auto existing = std::find_if(pending.begin(), pending.end(), [command](const FeatureMessage& queued) {
					return queued.command<ChatCommand>() == command;
				});
				if (existing != pending.end())
				{
					*existing = message;
					return;
				}
			}
			if (pending.size() >= MaxQueuedChatMessages)
			{
				vWarning() << "chat queue is full for" << targetId << "conversation" << chatId;
				return;
			}
			pending.append(message);
		}
		return;
	}
}



void TextMessageFeaturePlugin::persistPendingDeliveries(const QString& chatId,
													   const QString& targetId,
													   const QList<FeatureMessage>& messages)
{
	QVariantList persisted;
	for (const auto& queued : messages)
	{
		if (queued.command<ChatCommand>() == ChatCommand::DeliverMessage)
		{
			persisted.append(QVariantMap{
				{QStringLiteral("id"), queued.argument(Argument::MessageId)},
				{QStringLiteral("sender"), queued.argument(Argument::Sender)},
				{QStringLiteral("recipient"), queued.argument(Argument::Recipient)},
				{QStringLiteral("senderName"), queued.argument(Argument::SenderName)},
				{QStringLiteral("text"), queued.argument(Argument::Text)}
			});
		}
	}
	QSettings().setValue(chatDeliveryPendingKey(chatId, targetId), persisted);
}



void TextMessageFeaturePlugin::sendChatMessage(const QString& chatId)
{
	auto sessionIt = m_chatSessions.find(chatId);
	if (sessionIt == m_chatSessions.end() || m_chatPaused || sessionIt->input == nullptr)
	{
		return;
	}

	const auto text = sessionIt->input->toPlainText().trimmed().left(MaxChatMessageLength);
	if (text.isEmpty())
	{
		return;
	}

	const auto messageId = QUuid::createUuid().toString(QUuid::WithoutBraces);
	const auto messageIdentity = chatMessageIdentity(QStringLiteral("teacher"), messageId);
	sessionIt->messageSenders.insert(messageIdentity, QStringLiteral("teacher"));
	QSettings().setValue(chatMessageSenderKey(chatId, messageIdentity), QStringLiteral("teacher"));
	auto recipientId = sessionIt->recipientSelector ? sessionIt->recipientSelector->currentData().toString()
													: QStringLiteral("all");
	const auto recipientName = recipientId == QLatin1String("all")
								   ? tr("all selected students")
								   : sessionIt->participantNames.value(recipientId, recipientId);
	appendToChat(chatId, tr("Teacher to %1").arg(recipientName), text);

	auto outgoing = FeatureMessage{m_chatFeature.uid(), ChatCommand::DeliverMessage}
						.addArgument(Argument::ChatId, chatId)
						.addArgument(Argument::MessageId, messageId)
						.addArgument(Argument::Sender, QStringLiteral("teacher"))
						.addArgument(Argument::Recipient, recipientId)
						.addArgument(Argument::SenderName, tr("Teacher"))
						.addArgument(Argument::Text, text);

	for (const auto& participant : sessionIt->participants)
	{
		if (recipientId == QLatin1String("all") || recipientId == participantId(participant))
		{
			sendToParticipant(chatId, participantId(participant), outgoing);
		}
	}

	sessionIt->input->clear();
}



void TextMessageFeaturePlugin::updateChatPolicy()
{
	for (auto sessionIt = m_chatSessions.begin(); sessionIt != m_chatSessions.end(); ++sessionIt)
	{
		const auto chatId = sessionIt.key();
		const auto policy = FeatureMessage{m_chatFeature.uid(), ChatCommand::SetPolicy}
								.addArgument(Argument::ChatId, chatId)
								.addArgument(Argument::Paused, m_chatPaused);
		for (const auto& participant : sessionIt->participants)
		{
			QVariantMap allowedRecipients;
			allowedRecipients.insert(QStringLiteral("teacher"), tr("Teacher"));
			allowedRecipients.insert(QStringLiteral("all"), tr("All authorized students"));
			const auto participantIdValue = participantId(participant);
			for (const auto& peer : sessionIt->participants)
			{
				const auto peerId = participantId(peer);
				if (peerId != participantIdValue &&
					sessionIt->allowedPairs.value(pairKey(participantIdValue, peerId), false))
				{
					allowedRecipients.insert(peerId, sessionIt->participantNames.value(peerId, peerId));
				}
			}
			auto participantPolicy = policy;
			participantPolicy.addArgument(Argument::Recipients, allowedRecipients);
			sendToParticipant(chatId, participantIdValue, participantPolicy);
			auto& pending = sessionIt->pendingMessages[participantIdValue];
			const auto pendingSize = pending.size();
			const auto isUnauthorized = [this, &sessionIt, &participantIdValue](const FeatureMessage& queued) {
				if (queued.command<ChatCommand>() != ChatCommand::DeliverMessage ||
					queued.argument(Argument::Sender).toString() == QLatin1String("teacher"))
				{
					return false;
				}
				return sessionIt->allowedPairs.value(
					pairKey(queued.argument(Argument::Sender).toString(), participantIdValue), false) == false;
			};
			pending.erase(std::remove_if(pending.begin(), pending.end(), isUnauthorized), pending.end());
			if (pending.size() != pendingSize)
			{
				persistPendingDeliveries(chatId, participantIdValue, pending);
			}
			if (m_chatPaused == false && participant->state() == ComputerControlInterface::State::Connected)
			{
				for (const auto& pendingMessage : pending)
				{
					if (pendingMessage.command<ChatCommand>() == ChatCommand::DeliverMessage)
					{
						participant->sendFeatureMessage(pendingMessage);
					}
				}
			}
		}
		if (sessionIt->input)
		{
			sessionIt->input->setEnabled(m_chatPaused == false);
		}
		if (sessionIt->dialog)
		{
			if (auto sendButton = sessionIt->dialog->findChild<QPushButton*>(QStringLiteral("chatSendButton")))
			{
				sendButton->setEnabled(m_chatPaused == false && sessionIt->input &&
									   sessionIt->input->toPlainText().trimmed().isEmpty() == false);
			}
			if (auto pauseCheckBox = sessionIt->dialog->findChild<QCheckBox*>(QStringLiteral("chatPauseCheckBox")))
			{
				const QSignalBlocker blocker(pauseCheckBox);
				pauseCheckBox->setChecked(m_chatPaused);
			}
		}
	}
}



void TextMessageFeaturePlugin::appendToChat(const QString& chatId, const QString& sender, const QString& text)
{
	auto sessionIt = m_chatSessions.find(chatId);
	if (sessionIt == m_chatSessions.end())
	{
		return;
	}

	sessionIt->historyEntries.append(escapedChatEntry(sender, text));
	while (sessionIt->historyEntries.size() > MaxChatHistoryEntries)
	{
		sessionIt->historyEntries.removeFirst();
	}
	QSettings().setValue(chatHistoryKey(chatId), sessionIt->historyEntries);

	if (sessionIt->history)
	{
		sessionIt->history->setHtml(sessionIt->historyEntries.join(QStringLiteral("<br>")));
		sessionIt->history->verticalScrollBar()->setValue(sessionIt->history->verticalScrollBar()->maximum());
		if (sessionIt->dialog && sessionIt->dialog->isActiveWindow() == false)
		{
			QApplication::alert(sessionIt->dialog, 5000);
		}
	}
}



void TextMessageFeaturePlugin::sendUnreadReadReceipts(VeyonWorkerInterface& worker, const QString& chatId)
{
	auto unread = m_workerUnreadMessages.value(chatId);
	auto readIds = QSettings().value(chatReadKey(chatId)).toStringList();
	for (auto it = unread.begin(); it != unread.end();)
	{
		const auto separator = it->indexOf(QChar(0x1f));
		if (separator < 0)
		{
			vWarning() << "discarding invalid unread chat message identity";
			it = unread.erase(it);
			continue;
		}
		const auto senderId = it->left(separator);
		const auto messageId = it->mid(separator + 1);
		if (worker.sendFeatureMessageReply(
				FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageRead}
					.addArgument(Argument::ChatId, chatId)
					.addArgument(Argument::MessageId, messageId)
					.addArgument(Argument::Sender, senderId)))
		{
			if (readIds.contains(*it) == false)
			{
				readIds.append(*it);
			}
			it = unread.erase(it);
		}
		else
		{
			++it;
		}
	}

	while (readIds.size() > MaxChatHistoryEntries)
	{
		readIds.removeFirst();
	}
	QSettings().setValue(chatReadKey(chatId), readIds);
	m_workerUnreadMessages.insert(chatId, unread);
}



bool TextMessageFeaturePlugin::handleFeatureMessage(VeyonServerInterface& server,
													const MessageContext& messageContext,
													const FeatureMessage& message)
{
	if (message.featureUid() == m_textMessageFeature.uid())
	{
		server.featureWorkerManager().sendMessageToUnmanagedSessionWorker(message);
		return true;
	}

	if (message.featureUid() != m_chatFeature.uid())
	{
		return false;
	}

	const auto command = message.command<ChatCommand>();
	if (command != ChatCommand::OpenConversation && command != ChatCommand::DeliverMessage &&
		command != ChatCommand::SetPolicy && command != ChatCommand::MessageAccepted)
	{
		return false;
	}

	const auto chatId = message.argument(Argument::ChatId).toString();
	if (chatId.isEmpty())
	{
		vWarning() << "ignoring chat command without a conversation ID";
		return true;
	}

	if (m_serverChatContexts.contains(chatId) == false && m_serverChatContexts.size() >= MaxTrackedServerChats)
	{
		for (auto it = m_serverChatContexts.begin(); it != m_serverChatContexts.end();)
		{
			if (it->ioDevice() == nullptr)
			{
				it = m_serverChatContexts.erase(it);
			}
			else
			{
				++it;
			}
		}
		if (m_serverChatContexts.size() >= MaxTrackedServerChats)
		{
			vWarning() << "maximum number of active chat conversations reached";
			return true;
		}
	}

	m_serverChatContexts.insert(chatId, messageContext);
	server.featureWorkerManager().sendMessageToUnmanagedSessionWorker(message);

	auto pending = m_pendingServerMessages.take(chatId);
	QList<FeatureMessage> notSent;
	for (const auto& queuedMessage : pending)
	{
		if (server.sendFeatureMessageReply(messageContext, queuedMessage) == false)
		{
			notSent.append(queuedMessage);
		}
	}
	if (notSent.isEmpty() == false)
	{
		m_pendingServerMessages.insert(chatId, notSent);
	}

	return true;
}



bool TextMessageFeaturePlugin::handleFeatureMessage(ComputerControlInterface::Pointer computerControlInterface,
													const FeatureMessage& message)
{
	if (message.featureUid() != m_chatFeature.uid())
	{
		return false;
	}

	const auto chatId = message.argument(Argument::ChatId).toString();
	auto sessionIt = m_chatSessions.find(chatId);
	if (sessionIt == m_chatSessions.end())
	{
		return true;
	}

	const auto sourceId = participantId(computerControlInterface);
	if (message.command<ChatCommand>() == ChatCommand::StudentMessage)
	{
		if (m_chatPaused || sessionIt->participants.contains(computerControlInterface) == false)
		{
			sendToParticipant(chatId, sourceId,
							  FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageAccepted}
								  .addArgument(Argument::ChatId, chatId)
								  .addArgument(Argument::MessageId, message.argument(Argument::MessageId))
								  .addArgument(Argument::Allowed, false));
			return true;
		}

		const auto messageId = message.argument(Argument::MessageId).toString();
		const auto text = message.argument(Argument::Text).toString().left(MaxChatMessageLength);
		if (messageId.isEmpty() || text.trimmed().isEmpty())
		{
			vWarning() << "ignoring invalid student chat message";
			return true;
		}

		auto requestedRecipient = message.argument(Argument::Recipient).toString();
		if (requestedRecipient.isEmpty())
		{
			requestedRecipient = QStringLiteral("teacher");
		}
		bool recipientAuthorized = requestedRecipient == QLatin1String("teacher") ||
								   requestedRecipient == QLatin1String("all");
		if (recipientAuthorized == false)
		{
			for (const auto& participant : sessionIt->participants)
			{
				const auto targetId = participantId(participant);
				if (targetId == requestedRecipient &&
					sessionIt->allowedPairs.value(pairKey(sourceId, targetId), false))
				{
					recipientAuthorized = true;
					break;
				}
			}
		}
		if (recipientAuthorized == false)
		{
			sendToParticipant(chatId, sourceId,
							  FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageAccepted}
								  .addArgument(Argument::ChatId, chatId)
								  .addArgument(Argument::MessageId, messageId)
								  .addArgument(Argument::Allowed, false));
			return true;
		}

		auto senderName = computerControlInterface->userFullName();
		if (senderName.isEmpty())
		{
			senderName = sessionIt->participantNames.value(sourceId, computerControlInterface->computerName());
		}
		auto receivedIds = QSettings().value(chatReceivedKey(chatId)).toStringList();
		const auto messageIdentity = chatMessageIdentity(sourceId, messageId);
		const auto duplicate = sessionIt->receivedMessageIds.contains(messageIdentity) ||
							   receivedIds.contains(messageIdentity);
		if (duplicate == false)
		{
			sessionIt->receivedMessageIds.insert(messageIdentity);
			receivedIds.append(messageIdentity);
			while (receivedIds.size() > MaxChatHistoryEntries)
			{
				receivedIds.removeFirst();
			}
			QSettings().setValue(chatReceivedKey(chatId), receivedIds);
			appendToChat(chatId, senderName, text);
		}
		if (sessionIt->receivedMessageIds.size() >= MaxChatHistoryEntries)
		{
			sessionIt->receivedMessageIds.clear();
			for (const auto& receivedId : receivedIds)
			{
				sessionIt->receivedMessageIds.insert(receivedId);
			}
		}
		sessionIt->messageSenders.insert(messageIdentity, sourceId);
		QSettings().setValue(chatMessageSenderKey(chatId, messageIdentity), sourceId);

		for (const auto& participant : sessionIt->participants)
		{
			const auto targetId = participantId(participant);
			if (targetId == sourceId || requestedRecipient == QLatin1String("teacher") ||
				(requestedRecipient != QLatin1String("all") && requestedRecipient != targetId) ||
				sessionIt->allowedPairs.value(pairKey(sourceId, targetId), false) == false)
			{
				continue;
			}

			sendToParticipant(chatId, targetId,
							  FeatureMessage{m_chatFeature.uid(), ChatCommand::DeliverMessage}
								  .addArgument(Argument::ChatId, chatId)
								  .addArgument(Argument::MessageId, messageId)
								  .addArgument(Argument::Sender, sourceId)
								  .addArgument(Argument::Recipient, targetId)
								  .addArgument(Argument::SenderName, senderName)
								  .addArgument(Argument::Text, text));
		}

		if (sessionIt->dialog && sessionIt->dialog->isActiveWindow())
		{
			sendToParticipant(chatId, sourceId,
							  FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageRead}
								  .addArgument(Argument::ChatId, chatId)
								  .addArgument(Argument::MessageId, messageId)
								  .addArgument(Argument::SenderName, tr("Teacher")));
		}
		else
		{
			sessionIt->unreadMessages[sourceId].insert(messageId);
		}

		sendToParticipant(chatId, sourceId,
						  FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageAccepted}
							  .addArgument(Argument::ChatId, chatId)
							  .addArgument(Argument::MessageId, messageId)
							  .addArgument(Argument::Allowed, true));
		return true;
	}

	if (message.command<ChatCommand>() == ChatCommand::MessageDelivered ||
		message.command<ChatCommand>() == ChatCommand::MessageRead)
	{
		if (sessionIt->participants.contains(computerControlInterface) == false)
		{
			vWarning() << "ignoring chat status from a non-participant" << sourceId;
			return true;
		}
		const auto messageId = message.argument(Argument::MessageId).toString();
		const auto messageIdentity = chatMessageIdentity(message.argument(Argument::Sender).toString(), messageId);
		const auto senderId = sessionIt->messageSenders.value(
			messageIdentity, QSettings().value(chatMessageSenderKey(chatId, messageIdentity)).toString());
		if (senderId.isEmpty())
		{
			vWarning() << "ignoring chat status for an unknown message" << messageId;
			return true;
		}
		auto& pending = sessionIt->pendingMessages[sourceId];
		pending.erase(std::remove_if(pending.begin(), pending.end(), [&messageIdentity](const FeatureMessage& queued) {
			return queued.command<ChatCommand>() == ChatCommand::DeliverMessage &&
				   chatMessageIdentity(queued.argument(Argument::Sender).toString(),
									   queued.argument(Argument::MessageId).toString()) == messageIdentity;
		}), pending.end());
		persistPendingDeliveries(chatId, sourceId, pending);
		const auto status = message.command<ChatCommand>() == ChatCommand::MessageRead
								? tr("Read by %1").arg(sessionIt->participantNames.value(sourceId, sourceId))
								: tr("Delivered to %1").arg(sessionIt->participantNames.value(sourceId, sourceId));
		appendToChat(chatId, tr("Status"), status);

		if (senderId.isEmpty() == false && senderId != QStringLiteral("teacher") && senderId != sourceId)
		{
			const auto statusCommand = message.command<ChatCommand>();
			sendToParticipant(chatId, senderId,
							  FeatureMessage{m_chatFeature.uid(), statusCommand}
								  .addArgument(Argument::ChatId, chatId)
								  .addArgument(Argument::MessageId, messageId)
								  .addArgument(Argument::SenderName, sessionIt->participantNames.value(sourceId, sourceId)));
		}
		return true;
	}

	return true;
}



bool TextMessageFeaturePlugin::handleFeatureMessageFromWorker(VeyonServerInterface& server,
															  const FeatureMessage& message)
{
	if (message.featureUid() != m_chatFeature.uid())
	{
		return false;
	}

	const auto chatId = message.argument(Argument::ChatId).toString();
	if (chatId.isEmpty())
	{
		vWarning() << "ignoring worker chat message without a conversation ID";
		return true;
	}

	const auto command = message.command<ChatCommand>();
	if (command != ChatCommand::StudentMessage && command != ChatCommand::MessageDelivered &&
		command != ChatCommand::MessageRead)
	{
		vWarning() << "ignoring unsupported worker chat command" << int(command);
		return true;
	}

	const auto context = m_serverChatContexts.value(chatId);
	if (context.ioDevice() && server.sendFeatureMessageReply(context, message))
	{
		return true;
	}

	if (m_serverChatContexts.contains(chatId) == false)
	{
		if (command == ChatCommand::StudentMessage)
		{
			server.featureWorkerManager().sendMessageToUnmanagedSessionWorker(
				FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageAccepted}
					.addArgument(Argument::ChatId, chatId)
					.addArgument(Argument::MessageId, message.argument(Argument::MessageId))
					.addArgument(Argument::Allowed, false));
		}
		return true;
	}

	int totalQueued = 0;
	for (const auto& queued : m_pendingServerMessages)
	{
		totalQueued += queued.size();
	}
	if (totalQueued >= MaxTotalServerQueuedMessages)
	{
		vWarning() << "total server chat queue is full";
		return true;
	}

	auto& pending = m_pendingServerMessages[chatId];
	if (pending.size() >= MaxQueuedChatMessages)
	{
		vWarning() << "server chat queue is full for conversation" << chatId;
		return true;
	}
	pending.append(message);
	return true;
}



bool TextMessageFeaturePlugin::handleFeatureMessage(VeyonWorkerInterface& worker, const FeatureMessage& message)
{
	if (message.featureUid() == m_textMessageFeature.uid())
	{
		auto title = TextMessageSanitizer::sanitizeTitle(message.argument(Argument::Title).toString());
		if (title.isEmpty())
		{
			title = tr("Message from teacher");
		}

		const auto text = message.argument(Argument::Text).toString();
		if (text.size() > TextMessageSanitizer::MaxTextLength)
		{
			vWarning() << "text message exceeds length limit, truncating";
		}

		auto messageBox = new QMessageBox(static_cast<QMessageBox::Icon>(message.argument(Argument::Icon).toInt()),
										  title,
										  TextMessageSanitizer::sanitizeHtml(text));
		messageBox->setTextFormat(Qt::RichText);
		messageBox->setTextInteractionFlags(Qt::TextBrowserInteraction | Qt::TextSelectableByKeyboard);

		auto label = messageBox->findChild<QLabel*>(QStringLiteral("qt_msgbox_label"));
		if (label)
		{
			label->setOpenExternalLinks(false);
			connect(label, &QLabel::linkActivated, label, [](const QString& link) {
				const QUrl url(link.trimmed(), QUrl::StrictMode);
				if (TextMessageSanitizer::isAllowedLink(url))
				{
					QDesktopServices::openUrl(url);
				}
				else
				{
					vWarning() << "refusing to open link with disallowed scheme" << url.scheme();
				}
			});
		}
		else
		{
			vWarning() << "message box label not found, disabling rich text";
			messageBox->setTextFormat(Qt::PlainText);
			messageBox->setText(QTextDocumentFragment::fromHtml(messageBox->text()).toPlainText());
		}

		messageBox->setAttribute(Qt::WA_DeleteOnClose);
		messageBox->show();
		VeyonCore::platform().coreFunctions().raiseWindow(messageBox, true);

		return true;
	}

	if (message.featureUid() != m_chatFeature.uid())
	{
		return false;
	}

	const auto chatId = message.argument(Argument::ChatId).toString();
	if (chatId.isEmpty())
	{
		vWarning() << "ignoring worker chat command without a conversation ID";
		return true;
	}

	auto dialog = m_workerChatDialogs.value(chatId);
	auto recipientSelector = m_workerChatRecipients.value(chatId);
	auto history = m_workerChatHistories.value(chatId);
	auto input = m_workerChatInputs.value(chatId);

	const auto ensureWindow = [&]() {
		if (dialog)
		{
			return;
		}

		dialog = new QDialog;
		dialog->setAttribute(Qt::WA_DeleteOnClose);
		dialog->setWindowTitle(tr("Veyon chat"));
		dialog->resize(520, 420);
		auto layout = new QVBoxLayout(dialog);
		history = new QTextBrowser(dialog);
		history->setOpenLinks(false);
		layout->addWidget(history, 1);
		layout->addWidget(new QLabel(tr("To:"), dialog));
		recipientSelector = new QComboBox(dialog);
		recipientSelector->addItem(tr("Teacher"), QStringLiteral("teacher"));
		layout->addWidget(recipientSelector);
		input = new QTextEdit(dialog);
		input->setMaximumHeight(90);
		input->setPlaceholderText(tr("Type a message..."));
		layout->addWidget(input);
		auto sendButton = new QPushButton(tr("Send"), dialog);
		sendButton->setObjectName(QStringLiteral("chatSendButton"));
		sendButton->setEnabled(false);
		layout->addWidget(sendButton);

		QSettings settings;
		const auto oldHistory = settings.value(chatHistoryKey(chatId)).toStringList();
		history->setHtml(oldHistory.join(QStringLiteral("<br>")));
		m_workerChatDialogs.insert(chatId, dialog);
		m_workerChatRecipients.insert(chatId, recipientSelector);
		m_workerChatHistories.insert(chatId, history);
		m_workerChatInputs.insert(chatId, input);

		connect(sendButton, &QPushButton::clicked, dialog,
				[this, &worker, chatId, input, history, recipientSelector, sendButton]() {
			const auto text = input->toPlainText().trimmed().left(MaxChatMessageLength);
			if (text.isEmpty() || m_workerChatPaused.value(chatId, false))
			{
				return;
			}
			auto pending = QSettings().value(chatPendingKey(chatId)).toList();
			if (pending.size() >= MaxQueuedChatMessages)
			{
				vWarning() << "student chat queue is full for conversation" << chatId;
				return;
			}

			const auto messageId = QUuid::createUuid().toString(QUuid::WithoutBraces);
			auto username = VeyonCore::platform().userFunctions().queryCurrentUserProperty(
				PlatformUserFunctions::UserProperty::FullName);
			if (username.isEmpty())
			{
				username = VeyonCore::platform().userFunctions().queryCurrentUserProperty(
					PlatformUserFunctions::UserProperty::LoginName);
			}
			if (username.isEmpty())
			{
				username = tr("Student");
			}

			const auto recipient = recipientSelector->currentData().toString();
			const auto recipientName = recipientSelector->currentText();
			const auto entry = escapedChatEntry(tr("You to %1 (pending)").arg(recipientName), text);
			auto entries = QSettings().value(chatHistoryKey(chatId)).toStringList();
			entries.append(entry);
			while (entries.size() > MaxChatHistoryEntries)
			{
				entries.removeFirst();
			}
			QSettings().setValue(chatHistoryKey(chatId), entries);
			history->setHtml(entries.join(QStringLiteral("<br>")));

			QVariantMap pendingMessage{
				{QStringLiteral("id"), messageId},
				{QStringLiteral("text"), text},
				{QStringLiteral("sender"), username},
				{QStringLiteral("recipient"), recipient}
			};
			pending.append(pendingMessage);
			QSettings().setValue(chatPendingKey(chatId), pending);

			const auto sent = worker.sendFeatureMessageReply(
				FeatureMessage{m_chatFeature.uid(), ChatCommand::StudentMessage}
					.addArgument(Argument::ChatId, chatId)
					.addArgument(Argument::MessageId, messageId)
					.addArgument(Argument::Recipient, recipient)
					.addArgument(Argument::SenderName, username)
					.addArgument(Argument::Text, text));
			if (sent == false)
			{
				vWarning() << "could not queue student chat message" << messageId;
			}
			input->clear();
			sendButton->setEnabled(false);
		});
		connect(input, &QTextEdit::textChanged, dialog, [input, sendButton, this, chatId]() {
			sendButton->setEnabled(input->toPlainText().trimmed().isEmpty() == false &&
									m_workerChatPaused.value(chatId, false) == false);
		});
		connect(qApp, &QApplication::focusChanged, dialog,
				[this, &worker, chatId, dialog](QWidget*, QWidget*) {
			if (dialog->isActiveWindow())
			{
				sendUnreadReadReceipts(worker, chatId);
			}
		});
	}

	const auto command = message.command<ChatCommand>();
	if (command == ChatCommand::OpenConversation)
	{
		ensureWindow();
		const auto seenIds = QSettings().value(chatSeenKey(chatId)).toStringList();
		const auto readIds = QSettings().value(chatReadKey(chatId)).toStringList();
		for (const auto& seenId : seenIds)
		{
			m_workerSeenMessages.insert(chatId + QLatin1Char(':') + seenId);
			if (readIds.contains(seenId) == false)
			{
				m_workerUnreadMessages[chatId].insert(seenId);
			}
		}
		const auto pending = QSettings().value(chatPendingKey(chatId)).toList();
		for (const auto& item : pending)
		{
			const auto fields = item.toMap();
			if (worker.sendFeatureMessageReply(
				FeatureMessage{m_chatFeature.uid(), ChatCommand::StudentMessage}
					.addArgument(Argument::ChatId, chatId)
					.addArgument(Argument::MessageId, fields.value(QStringLiteral("id")))
					.addArgument(Argument::Recipient, fields.value(QStringLiteral("recipient")))
					.addArgument(Argument::SenderName, fields.value(QStringLiteral("sender")))
					.addArgument(Argument::Text, fields.value(QStringLiteral("text")))) == false)
			{
				vWarning() << "could not retry pending student chat message"
						   << fields.value(QStringLiteral("id")).toString();
			}
		}
		dialog->show();
		dialog->raise();
		dialog->activateWindow();
		QTimer::singleShot(0, dialog, [this, &worker, chatId, dialog]() {
			if (dialog->isActiveWindow())
			{
				sendUnreadReadReceipts(worker, chatId);
			}
		});
		return true;
	}

	if (command == ChatCommand::DeliverMessage)
	{
		ensureWindow();
		const auto messageId = message.argument(Argument::MessageId).toString();
		const auto sender = message.argument(Argument::SenderName).toString();
		auto senderId = message.argument(Argument::Sender).toString();
		if (senderId.isEmpty())
		{
			senderId = QStringLiteral("teacher");
		}
		const auto text = message.argument(Argument::Text).toString().left(MaxChatMessageLength);
		const auto messageIdentity = chatMessageIdentity(senderId, messageId);
		const auto seenKey = chatId + QLatin1Char(':') + messageIdentity;
		auto seenIds = QSettings().value(chatSeenKey(chatId)).toStringList();
		const auto readIds = QSettings().value(chatReadKey(chatId)).toStringList();
		if (m_workerSeenMessages.contains(seenKey) == false && seenIds.contains(messageIdentity) == false)
		{
			m_workerSeenMessages.insert(seenKey);
			seenIds.append(messageIdentity);
			while (seenIds.size() > MaxChatHistoryEntries)
			{
				seenIds.removeFirst();
			}
			QSettings().setValue(chatSeenKey(chatId), seenIds);
			auto entries = QSettings().value(chatHistoryKey(chatId)).toStringList();
			entries.append(escapedChatEntry(sender, text));
			while (entries.size() > MaxChatHistoryEntries)
			{
				entries.removeFirst();
			}
			QSettings().setValue(chatHistoryKey(chatId), entries);
			history->setHtml(entries.join(QStringLiteral("<br>")));
			QApplication::alert(dialog, 5000);
		}
		if (readIds.contains(messageIdentity) == false)
		{
			m_workerUnreadMessages[chatId].insert(messageIdentity);
		}
		dialog->show();

		if (worker.sendFeatureMessageReply(
			FeatureMessage{m_chatFeature.uid(), ChatCommand::MessageDelivered}
				.addArgument(Argument::ChatId, chatId)
				.addArgument(Argument::MessageId, messageId)
				.addArgument(Argument::Sender, senderId)) == false)
		{
			vWarning() << "could not acknowledge delivered chat message" << messageId;
		}
		QTimer::singleShot(0, dialog, [this, &worker, chatId, dialog]() {
			if (dialog->isActiveWindow())
			{
				sendUnreadReadReceipts(worker, chatId);
			}
		});
		return true;
	}

	if (command == ChatCommand::SetPolicy)
	{
		ensureWindow();
		const auto paused = message.argument(Argument::Paused).toBool();
		m_workerChatPaused.insert(chatId, paused);
		input->setEnabled(paused == false);
		auto sendButton = dialog->findChild<QPushButton*>(QStringLiteral("chatSendButton"));
		if (sendButton)
		{
			sendButton->setEnabled(paused == false && input->toPlainText().trimmed().isEmpty() == false);
		}
		const auto selectedRecipient = recipientSelector->currentData().toString();
		recipientSelector->clear();
		const auto recipients = message.argument(Argument::Recipients).toMap();
		for (auto it = recipients.cbegin(); it != recipients.cend(); ++it)
		{
			recipientSelector->addItem(it.value().toString(), it.key());
		}
		auto selectedIndex = recipientSelector->findData(selectedRecipient);
		if (selectedIndex < 0)
		{
			selectedIndex = recipientSelector->findData(QStringLiteral("teacher"));
		}
		if (selectedIndex >= 0)
		{
			recipientSelector->setCurrentIndex(selectedIndex);
		}
		return true;
	}

	if (command == ChatCommand::MessageAccepted)
	{
		const auto messageId = message.argument(Argument::MessageId).toString();
		auto pending = QSettings().value(chatPendingKey(chatId)).toList();
		for (auto it = pending.begin(); it != pending.end();)
		{
			if (it->toMap().value(QStringLiteral("id")).toString() == messageId)
			{
				it = pending.erase(it);
			}
			else
			{
				++it;
			}
		}
		QSettings().setValue(chatPendingKey(chatId), pending);

		ensureWindow();
		const auto allowed = message.argument(Argument::Allowed).toBool();
		auto entries = QSettings().value(chatHistoryKey(chatId)).toStringList();
		entries.append(escapedChatEntry(tr("Status"),
										allowed ? tr("Message delivered to the teacher.")
												: tr("The teacher has suspended or blocked this chat.")));
		while (entries.size() > MaxChatHistoryEntries)
		{
			entries.removeFirst();
		}
		QSettings().setValue(chatHistoryKey(chatId), entries);
		history->setHtml(entries.join(QStringLiteral("<br>")));
		return true;
	}

	if (command == ChatCommand::MessageDelivered || command == ChatCommand::MessageRead)
	{
		ensureWindow();
		const auto status = command == ChatCommand::MessageRead
								? tr("Read by %1").arg(message.argument(Argument::SenderName).toString())
								: tr("Delivered to %1").arg(message.argument(Argument::SenderName).toString());
		auto entries = QSettings().value(chatHistoryKey(chatId)).toStringList();
		entries.append(escapedChatEntry(tr("Status"), status));
		while (entries.size() > MaxChatHistoryEntries)
		{
			entries.removeFirst();
		}
		QSettings().setValue(chatHistoryKey(chatId), entries);
		history->setHtml(entries.join(QStringLiteral("<br>")));
		return true;
	}

	return true;
}
