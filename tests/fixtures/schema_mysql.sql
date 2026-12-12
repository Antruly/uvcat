SET FOREIGN_KEY_CHECKS=0;
-- uvcat SQL dump
-- schema: uvcat_test
-- created: 2026-12-10T22:02:42Z

SET NAMES utf8mb4;

DROP TABLE IF EXISTS `orders`;
CREATE TABLE `orders` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `user_id` int unsigned NOT NULL,
  `amount` decimal(12,2) NOT NULL,
  `status` enum('pending','paid','shipped','cancelled') NOT NULL DEFAULT 'pending',
  `note` varchar(255) DEFAULT NULL,
  `created_at` datetime NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (`id`),
  KEY `idx_user` (`user_id`),
  CONSTRAINT `fk_orders_user` FOREIGN KEY (`user_id`) REFERENCES `users` (`id`) ON DELETE CASCADE
) ENGINE=InnoDB AUTO_INCREMENT=7 DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

INSERT INTO `orders` (`id`, `user_id`, `amount`, `status`, `note`, `created_at`) VALUES ('4', '1', '99.9', 'paid', '首单', '2026-12-10 21:45:08');
INSERT INTO `orders` (`id`, `user_id`, `amount`, `status`, `note`, `created_at`) VALUES ('5', '1', '250', 'pending', NULL, '2026-12-10 21:45:08');
INSERT INTO `orders` (`id`, `user_id`, `amount`, `status`, `note`, `created_at`) VALUES ('6', '2', '15.5', 'shipped', '加急', '2026-12-10 21:45:08');

DROP TABLE IF EXISTS `tmp_t`;
CREATE TABLE `tmp_t` (
  `id` int NOT NULL,
  `v` varchar(10) COLLATE utf8mb4_unicode_ci DEFAULT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;


DROP TABLE IF EXISTS `users`;
CREATE TABLE `users` (
  `id` int unsigned NOT NULL AUTO_INCREMENT,
  `name` varchar(64) NOT NULL,
  `email` varchar(128) DEFAULT NULL,
  `age` tinyint unsigned DEFAULT NULL,
  `balance` decimal(12,2) NOT NULL DEFAULT '0.00',
  `bio` text,
  `avatar` blob,
  `is_active` tinyint(1) NOT NULL DEFAULT '1',
  `created_at` datetime NOT NULL DEFAULT CURRENT_TIMESTAMP,
  `updated_at` timestamp NULL DEFAULT NULL ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (`id`),
  UNIQUE KEY `uk_email` (`email`),
  KEY `idx_age` (`age`),
  KEY `idx_name_age` (`name`,`age`)
) ENGINE=InnoDB AUTO_INCREMENT=26 DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci COMMENT='用户表';

INSERT INTO `users` (`id`, `name`, `email`, `age`, `balance`, `bio`, `avatar`, `is_active`, `created_at`, `updated_at`) VALUES ('1', '张三', 'zhang@example.com', '45', '1500.5', '第一个用户', NULL, '1', '2026-12-10 21:45:08', '2026-12-10 21:56:32');
INSERT INTO `users` (`id`, `name`, `email`, `age`, `balance`, `bio`, `avatar`, `is_active`, `created_at`, `updated_at`) VALUES ('2', '李四', 'li@example.com', '30', '220', NULL, NULL, '1', '2026-12-10 21:45:08', '2026-12-10 21:56:32');
INSERT INTO `users` (`id`, `name`, `email`, `age`, `balance`, `bio`, `avatar`, `is_active`, `created_at`, `updated_at`) VALUES ('3', '王五', NULL, '25', '0', '无邮箱', NULL, '0', '2026-12-10 21:45:08', '2026-12-10 21:56:11');


SET FOREIGN_KEY_CHECKS=1;

-- ---- 视图与分页用表（验收脚本依赖，本地导出时漏了）---------------------
DROP TABLE IF EXISTS `uv_page_t`;
CREATE TABLE `uv_page_t` (
  `id` int NOT NULL,
  `v` varchar(20) DEFAULT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

DROP VIEW IF EXISTS `v_active_users`;
CREATE VIEW `v_active_users` AS
  SELECT `id`, `name`, `email` FROM `users` WHERE `is_active` = 1;

SET FOREIGN_KEY_CHECKS=1;
