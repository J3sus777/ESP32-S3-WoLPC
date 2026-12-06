#pragma once
// Індикація вбудованим RGB-світлодіодом:
//   кнопка BOOT утримується (до скидання) -> синій світиться постійно
//   скидання виконано / очікування додавання в Matter -> синій блимає
//   інакше                        -> вимкнено
void status_led_start();
void status_led_set_button_held(bool held);
void status_led_set_awaiting_commissioning(bool awaiting);
